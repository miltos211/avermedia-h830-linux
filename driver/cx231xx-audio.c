// SPDX-License-Identifier: GPL-2.0-or-later
/*
 *  Conexant Cx231xx audio extension
 *
 *  Copyright (C) 2008 <srinivasa.deevi at conexant dot com>
 *       Based on em28xx driver
 *  Modified 2026 for the AVerMedia H830
 */

#include "cx231xx.h"
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/sound.h>
#include <linux/spinlock.h>
#include <linux/soundcard.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/info.h>
#include <sound/initval.h>
#include <sound/control.h>
#include <media/v4l2-common.h>

static int debug;
module_param(debug, int, 0644);
MODULE_PARM_DESC(debug, "activates debug info");

static int index[SNDRV_CARDS] = SNDRV_DEFAULT_IDX;

/*
 * The endpoint can go quiet while its URBs still complete, and ALSA would then
 * wait forever. So fail the capture after this long without data.
 */
static int audio_stall_ms = 2000;
module_param(audio_stall_ms, int, 0644);
MODULE_PARM_DESC(audio_stall_ms,
		 "ms without audio data before the capture is failed (0 = never)");

static void cx231xx_audio_abort(struct cx231xx *dev, snd_pcm_state_t state)
{
	struct snd_pcm_substream *substream = dev->adev.capture_pcm_substream;
	unsigned long flags;

	if (!substream || !atomic_xchg(&dev->stream_started, 0))
		return;

	atomic_set(&dev->adev.urb_errors, 0);

	snd_pcm_stream_lock_irqsave(substream, flags);
	if (snd_pcm_running(substream))
		snd_pcm_stop(substream, state);
	snd_pcm_stream_unlock_irqrestore(substream, flags);
}

static inline void cx231xx_audio_saw_data(struct cx231xx *dev)
{
	WRITE_ONCE(dev->adev.last_data, jiffies);
	atomic_set(&dev->adev.urb_errors, 0);
	atomic_set(&dev->adev.stalls, 0);
}

static void cx231xx_audio_stall_check(struct work_struct *work)
{
	struct cx231xx_audio *adev = container_of(to_delayed_work(work),
						  struct cx231xx_audio,
						  stall_work);
	struct cx231xx *dev = container_of(adev, struct cx231xx, adev);
	unsigned long timeout, last;

	if (audio_stall_ms <= 0 || !atomic_read(&dev->stream_started)) {
		dev_dbg(dev->dev, "stall check: not streaming, stopping\n");
		return;
	}

	last = READ_ONCE(adev->last_data);
	timeout = msecs_to_jiffies(audio_stall_ms);
	dev_dbg(dev->dev, "stall check: silent for %u ms (limit %d)\n",
		jiffies_to_msecs(jiffies - last), audio_stall_ms);

	if (time_after(jiffies, last + timeout)) {
		bool dead = atomic_inc_return(&adev->stalls) >= CX231XX_AUDIO_MAX_STALLS;

		dev_err(dev->dev,
			"no audio data for %u ms (stall %u); %s\n",
			jiffies_to_msecs(jiffies - last),
			atomic_read(&adev->stalls),
			dead ? "declaring the stream dead" : "failing the capture");

		cx231xx_audio_abort(dev, dead ? SNDRV_PCM_STATE_DISCONNECTED
					      : SNDRV_PCM_STATE_XRUN);
		return;
	}

	schedule_delayed_work(&adev->stall_work, max(timeout / 2, 1UL));
}

/* Only the trigger worker owns the URB arrays, including partial starts. */
static void cx231xx_audio_drain(struct cx231xx *dev)
{
	struct cx231xx_audio *adev = &dev->adev;
	unsigned int pipe;
	int i, ret;

	cancel_delayed_work_sync(&adev->stall_work);

	/*
	 * Stop the bridge before the URBs. If it keeps sending with nobody
	 * reading, the endpoint halts and the next capture gets -EPIPE.
	 */
	if (adev->ep_enabled) {
		mutex_lock(&dev->lock);
		if (!(dev->state & DEV_DISCONNECTED))
			cx231xx_capture_start(dev, 0, Audio);
		mutex_unlock(&dev->lock);
		adev->ep_enabled = false;
	}

	for (i = 0; i < CX231XX_AUDIO_BUFS; i++) {
		if (adev->urb[i]) {
			usb_kill_urb(adev->urb[i]);
			usb_free_urb(adev->urb[i]);
			adev->urb[i] = NULL;
		}
		kfree(adev->transfer_buffer[i]);
		adev->transfer_buffer[i] = NULL;
	}

	pipe = xchg(&adev->halted_pipe, 0);
	if (pipe && !(dev->state & DEV_DISCONNECTED)) {
		ret = usb_clear_halt(dev->udev, pipe);
		dev_info(dev->dev, "audio endpoint halt cleared: %s (%d)\n",
			 ret ? "failed" : "ok", ret);
	}
}

static void cx231xx_audio_isocirq(struct urb *urb)
{
	struct cx231xx *dev = urb->context;
	int i;
	unsigned int oldptr;
	int period_elapsed = 0;
	int status;
	unsigned char *cp;
	unsigned int stride;
	struct snd_pcm_substream *substream;
	struct snd_pcm_runtime *runtime;

	if (dev->state & DEV_DISCONNECTED) {
		cx231xx_audio_abort(dev, SNDRV_PCM_STATE_DISCONNECTED);
		return;
	}

	switch (urb->status) {
	case 0:		/* success */
	case -ETIMEDOUT:	/* NAK */
		break;
	case -ECONNRESET:	/* kill */
	case -ENOENT:
	case -ESHUTDOWN:
		return;
	case -EPIPE:
		/*
		 * Do not resubmit: only usb_clear_halt() helps, and that needs
		 * process context.
		 */
		if (!xchg(&dev->adev.halted_pipe, urb->pipe))
			dev_err(dev->dev, "audio endpoint halted (-EPIPE)\n");
		cx231xx_audio_abort(dev, SNDRV_PCM_STATE_DISCONNECTED);
		return;
	default:		/* error */
		dev_dbg(dev->dev, "urb completion error %d.\n",
			urb->status);
		if (atomic_inc_return(&dev->adev.urb_errors) > CX231XX_AUDIO_MAX_URB_ERRORS) {
			dev_err(dev->dev,
				"%u consecutive audio urb errors, last %d; failing the capture\n",
				atomic_read(&dev->adev.urb_errors), urb->status);
			cx231xx_audio_abort(dev, SNDRV_PCM_STATE_XRUN);
			return;
		}
		break;
	}

	if (atomic_read(&dev->stream_started) == 0)
		return;

	if (dev->adev.capture_pcm_substream) {
		substream = dev->adev.capture_pcm_substream;
		runtime = substream->runtime;
		stride = runtime->frame_bits >> 3;

		for (i = 0; i < urb->number_of_packets; i++) {
			unsigned long flags;
			int length = urb->iso_frame_desc[i].actual_length /
				     stride;
			cp = (unsigned char *)urb->transfer_buffer +
					      urb->iso_frame_desc[i].offset;

			if (!length)
				continue;

			cx231xx_audio_saw_data(dev);

			/* The ring copy below handles at most one wrap. */
			if (length > runtime->buffer_size) {
				cx231xx_audio_abort(dev, SNDRV_PCM_STATE_XRUN);
				return;
			}
			oldptr = dev->adev.hwptr_done_capture;
			if (oldptr + length >= runtime->buffer_size) {
				unsigned int cnt;

				cnt = runtime->buffer_size - oldptr;
				memcpy(runtime->dma_area + oldptr * stride, cp,
				       cnt * stride);
				memcpy(runtime->dma_area, cp + cnt * stride,
				       length * stride - cnt * stride);
			} else {
				memcpy(runtime->dma_area + oldptr * stride, cp,
				       length * stride);
			}

			snd_pcm_stream_lock_irqsave(substream, flags);

			dev->adev.hwptr_done_capture += length;
			if (dev->adev.hwptr_done_capture >=
						runtime->buffer_size)
				dev->adev.hwptr_done_capture -=
						runtime->buffer_size;

			dev->adev.capture_transfer_done += length;
			if (dev->adev.capture_transfer_done >=
				runtime->period_size) {
				dev->adev.capture_transfer_done -=
						runtime->period_size;
				period_elapsed = 1;
			}
			snd_pcm_stream_unlock_irqrestore(substream, flags);
		}
		if (period_elapsed)
			snd_pcm_period_elapsed(substream);
	}
	urb->status = 0;

	status = usb_submit_urb(urb, GFP_ATOMIC);
	if (status < 0) {
		dev_err(dev->dev,
			"resubmit of audio urb failed (error=%i)\n",
			status);
		cx231xx_audio_abort(dev, SNDRV_PCM_STATE_XRUN);
	}
	return;
}

static void cx231xx_audio_bulkirq(struct urb *urb)
{
	struct cx231xx *dev = urb->context;
	unsigned int oldptr;
	int period_elapsed = 0;
	int status;
	unsigned char *cp;
	unsigned int stride;
	struct snd_pcm_substream *substream;
	struct snd_pcm_runtime *runtime;

	if (dev->state & DEV_DISCONNECTED) {
		cx231xx_audio_abort(dev, SNDRV_PCM_STATE_DISCONNECTED);
		return;
	}

	switch (urb->status) {
	case 0:		/* success */
	case -ETIMEDOUT:	/* NAK */
		break;
	case -ECONNRESET:	/* kill */
	case -ENOENT:
	case -ESHUTDOWN:
		return;
	case -EPIPE:
		if (!xchg(&dev->adev.halted_pipe, urb->pipe))
			dev_err(dev->dev, "audio endpoint halted (-EPIPE)\n");
		cx231xx_audio_abort(dev, SNDRV_PCM_STATE_DISCONNECTED);
		return;
	default:		/* error */
		dev_dbg(dev->dev, "urb completion error %d.\n",
			urb->status);
		if (atomic_inc_return(&dev->adev.urb_errors) > CX231XX_AUDIO_MAX_URB_ERRORS) {
			dev_err(dev->dev,
				"%u consecutive audio urb errors, last %d; failing the capture\n",
				atomic_read(&dev->adev.urb_errors), urb->status);
			cx231xx_audio_abort(dev, SNDRV_PCM_STATE_XRUN);
			return;
		}
		break;
	}

	if (atomic_read(&dev->stream_started) == 0)
		return;

	if (dev->adev.capture_pcm_substream) {
		substream = dev->adev.capture_pcm_substream;
		runtime = substream->runtime;
		stride = runtime->frame_bits >> 3;

		if (1) {
			unsigned long flags;
			int length = urb->actual_length /
				     stride;
			cp = (unsigned char *)urb->transfer_buffer;

			if (length)
				cx231xx_audio_saw_data(dev);

			if (length > runtime->buffer_size) {
				cx231xx_audio_abort(dev, SNDRV_PCM_STATE_XRUN);
				return;
			}
			oldptr = dev->adev.hwptr_done_capture;
			if (oldptr + length >= runtime->buffer_size) {
				unsigned int cnt;

				cnt = runtime->buffer_size - oldptr;
				memcpy(runtime->dma_area + oldptr * stride, cp,
				       cnt * stride);
				memcpy(runtime->dma_area, cp + cnt * stride,
				       length * stride - cnt * stride);
			} else {
				memcpy(runtime->dma_area + oldptr * stride, cp,
				       length * stride);
			}

			snd_pcm_stream_lock_irqsave(substream, flags);

			dev->adev.hwptr_done_capture += length;
			if (dev->adev.hwptr_done_capture >=
						runtime->buffer_size)
				dev->adev.hwptr_done_capture -=
						runtime->buffer_size;

			dev->adev.capture_transfer_done += length;
			if (dev->adev.capture_transfer_done >=
				runtime->period_size) {
				dev->adev.capture_transfer_done -=
						runtime->period_size;
				period_elapsed = 1;
			}
			snd_pcm_stream_unlock_irqrestore(substream, flags);
		}
		if (period_elapsed)
			snd_pcm_period_elapsed(substream);
	}
	urb->status = 0;

	status = usb_submit_urb(urb, GFP_ATOMIC);
	if (status < 0) {
		dev_err(dev->dev,
			"resubmit of audio urb failed (error=%i)\n",
			status);
		cx231xx_audio_abort(dev, SNDRV_PCM_STATE_XRUN);
	}
	return;
}

static int cx231xx_init_audio_isoc(struct cx231xx *dev)
{
	int i, errCode;
	int sb_size;

	dev_dbg(dev->dev,
		"%s: Starting ISO AUDIO transfers\n", __func__);

	if (dev->state & DEV_DISCONNECTED)
		return -ENODEV;

	sb_size = CX231XX_ISO_NUM_AUDIO_PACKETS * dev->adev.max_pkt_size;

	for (i = 0; i < CX231XX_AUDIO_BUFS; i++) {
		struct urb *urb;
		int j, k;

		dev->adev.transfer_buffer[i] = kmalloc(sb_size, GFP_ATOMIC);
		if (!dev->adev.transfer_buffer[i])
			return -ENOMEM;

		memset(dev->adev.transfer_buffer[i], 0x80, sb_size);
		urb = usb_alloc_urb(CX231XX_ISO_NUM_AUDIO_PACKETS, GFP_ATOMIC);
		if (!urb)
			return -ENOMEM;

		urb->dev = dev->udev;
		urb->context = dev;
		urb->pipe = usb_rcvisocpipe(dev->udev,
						dev->adev.end_point_addr);
		urb->transfer_flags = URB_ISO_ASAP;
		urb->transfer_buffer = dev->adev.transfer_buffer[i];
		urb->interval = 1;
		urb->complete = cx231xx_audio_isocirq;
		urb->number_of_packets = CX231XX_ISO_NUM_AUDIO_PACKETS;
		urb->transfer_buffer_length = sb_size;

		for (j = k = 0; j < CX231XX_ISO_NUM_AUDIO_PACKETS;
			j++, k += dev->adev.max_pkt_size) {
			urb->iso_frame_desc[j].offset = k;
			urb->iso_frame_desc[j].length = dev->adev.max_pkt_size;
		}
		dev->adev.urb[i] = urb;
	}

	for (i = 0; i < CX231XX_AUDIO_BUFS; i++) {
		errCode = usb_submit_urb(dev->adev.urb[i], GFP_ATOMIC);
		if (errCode < 0)
			return errCode;
	}

	return errCode;
}

static int cx231xx_init_audio_bulk(struct cx231xx *dev)
{
	int i, errCode;
	int sb_size;

	dev_dbg(dev->dev,
		"%s: Starting BULK AUDIO transfers\n", __func__);

	if (dev->state & DEV_DISCONNECTED)
		return -ENODEV;

	sb_size = CX231XX_NUM_AUDIO_PACKETS * dev->adev.max_pkt_size;

	for (i = 0; i < CX231XX_AUDIO_BUFS; i++) {
		struct urb *urb;

		dev->adev.transfer_buffer[i] = kmalloc(sb_size, GFP_ATOMIC);
		if (!dev->adev.transfer_buffer[i])
			return -ENOMEM;

		memset(dev->adev.transfer_buffer[i], 0x80, sb_size);
		urb = usb_alloc_urb(CX231XX_NUM_AUDIO_PACKETS, GFP_ATOMIC);
		if (!urb)
			return -ENOMEM;

		urb->dev = dev->udev;
		urb->context = dev;
		urb->pipe = usb_rcvbulkpipe(dev->udev,
						dev->adev.end_point_addr);
		urb->transfer_flags = 0;
		urb->transfer_buffer = dev->adev.transfer_buffer[i];
		urb->complete = cx231xx_audio_bulkirq;
		urb->transfer_buffer_length = sb_size;

		dev->adev.urb[i] = urb;

	}

	for (i = 0; i < CX231XX_AUDIO_BUFS; i++) {
		errCode = usb_submit_urb(dev->adev.urb[i], GFP_ATOMIC);
		if (errCode < 0)
			return errCode;
	}

	return errCode;
}

static const struct snd_pcm_hardware snd_cx231xx_hw_capture = {
	.info = SNDRV_PCM_INFO_BLOCK_TRANSFER	|
	    SNDRV_PCM_INFO_MMAP			|
	    SNDRV_PCM_INFO_INTERLEAVED		|
	    SNDRV_PCM_INFO_MMAP_VALID,

	.formats = SNDRV_PCM_FMTBIT_S16_LE,

	.rates = SNDRV_PCM_RATE_CONTINUOUS | SNDRV_PCM_RATE_KNOT,

	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = 62720 * 8,	/* just about the value in usbaudio.c */
	.period_bytes_min = 64,		/* 12544/2, */
	.period_bytes_max = 12544,
	.periods_min = 2,
	.periods_max = 98,		/* 12544, */
};

static int snd_cx231xx_capture_open(struct snd_pcm_substream *substream)
{
	struct cx231xx *dev = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	int ret;

	runtime->hw = snd_cx231xx_hw_capture;
	ret = snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);
	if (ret < 0)
		return ret;

	mutex_lock(&dev->lock);
	if (dev->state & DEV_DISCONNECTED) {
		ret = -ENODEV;
		goto out;
	}

	/* PCM may open before the application selects FM or video. */
	mutex_lock(&dev->mode_lock);
	if (dev->mode_active == H830_MODE_DVB) {
		mutex_unlock(&dev->mode_lock);
		ret = -EBUSY;
		goto out;
	}
	dev->adev.users++;
	mutex_unlock(&dev->mode_lock);

	ret = cx231xx_set_alt_setting(dev, INDEX_AUDIO, dev->USE_ISO ? 1 : 0);
	if (ret < 0)
		goto release;
	dev->adev.capture_pcm_substream = substream;
	runtime->private_data = dev;
	ret = 0;
	goto out;
release:
	mutex_lock(&dev->mode_lock);
	dev->adev.users--;
	mutex_unlock(&dev->mode_lock);
out:
	mutex_unlock(&dev->lock);
	return ret;
}

/* ALSA may free runtime buffers before ->close, or prepare after XRUN. */
static void cx231xx_audio_stop_sync(struct cx231xx *dev)
{
	atomic_set(&dev->stream_started, 0);
	schedule_work(&dev->wq_trigger);
	flush_work(&dev->wq_trigger);
}

static int snd_cx231xx_sync_stop(struct snd_pcm_substream *substream)
{
	cx231xx_audio_stop_sync(snd_pcm_substream_chip(substream));
	return 0;
}

static int snd_cx231xx_pcm_close(struct snd_pcm_substream *substream)
{
	struct cx231xx *dev = snd_pcm_substream_chip(substream);

	cx231xx_audio_stop_sync(dev);
	dev->adev.capture_pcm_substream = NULL;
	mutex_lock(&dev->lock);
	if (!(dev->state & DEV_DISCONNECTED))
		cx231xx_set_alt_setting(dev, INDEX_AUDIO, 0);
	mutex_lock(&dev->mode_lock);
	dev->adev.users--;
	mutex_unlock(&dev->mode_lock);
	cx231xx_release_analog_mode(dev);
	mutex_unlock(&dev->lock);
	return 0;
}

static int snd_cx231xx_prepare(struct snd_pcm_substream *substream)
{
	struct cx231xx *dev = snd_pcm_substream_chip(substream);

	dev->adev.hwptr_done_capture = 0;
	dev->adev.capture_transfer_done = 0;

	return 0;
}

static void audio_trigger(struct work_struct *work)
{
	struct cx231xx *dev = container_of(work, struct cx231xx, wq_trigger);
	int ret;

	/*
	 * A stop and a start can arrive as one, so old URBs may still be
	 * running.
	 */
	cx231xx_audio_drain(dev);
	if (!atomic_read(&dev->stream_started) || (dev->state & DEV_DISCONNECTED))
		return;

	mutex_lock(&dev->lock);
	ret = dev->state & DEV_DISCONNECTED ? -ENODEV : is_fw_load(dev);
	if (ret == 0) {
		dev->radio_configured = false;
		ret = cx25840_call(dev, core, load_fw);
	}
	mutex_unlock(&dev->lock);
	if (ret < 0)
		goto failed;

	atomic_set(&dev->adev.urb_errors, 0);
	/* No URBs are queued yet, so a halt left by an earlier user can go. */
	if (!dev->USE_ISO) {
		ret = usb_clear_halt(dev->udev, usb_rcvbulkpipe(dev->udev,
						dev->adev.end_point_addr));
		if (ret < 0)
			goto failed;
	}

	ret = dev->USE_ISO ? cx231xx_init_audio_isoc(dev) :
			     cx231xx_init_audio_bulk(dev);
	if (ret < 0)
		goto failed;

	/* The stream may have been stopped in the meantime. */
	mutex_lock(&dev->lock);
	if (!atomic_read(&dev->stream_started)) {
		mutex_unlock(&dev->lock);
		cx231xx_audio_drain(dev);
		return;
	}
	if (dev->state & DEV_DISCONNECTED) {
		ret = -ENODEV;
	} else {
		dev->adev.ep_enabled = true;
		ret = cx231xx_capture_start(dev, 1, Audio);
	}
	mutex_unlock(&dev->lock);
	if (ret < 0)
		goto failed;

	WRITE_ONCE(dev->adev.last_data, jiffies);
	if (audio_stall_ms > 0 && atomic_read(&dev->stream_started))
		schedule_delayed_work(&dev->adev.stall_work,
			max(msecs_to_jiffies(audio_stall_ms) / 2, 1UL));
	return;

failed:
	dev_err(dev->dev, "audio startup failed: %d\n", ret);
	cx231xx_audio_abort(dev, ret == -ENODEV || ret == -EPIPE ?
			   SNDRV_PCM_STATE_DISCONNECTED : SNDRV_PCM_STATE_XRUN);
	cx231xx_audio_drain(dev);
}

static int snd_cx231xx_capture_trigger(struct snd_pcm_substream *substream,
				       int cmd)
{
	struct cx231xx *dev = snd_pcm_substream_chip(substream);
	int retval = 0;

	if (dev->state & DEV_DISCONNECTED)
		return -ENODEV;

	spin_lock(&dev->adev.slock);
	if (dev->adev.shutdown) {
		spin_unlock(&dev->adev.slock);
		return -ENODEV;
	}
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		atomic_set(&dev->stream_started, 1);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
		atomic_set(&dev->stream_started, 0);
		break;
	default:
		retval = -EINVAL;
		break;
	}
	if (!retval)
		schedule_work(&dev->wq_trigger);
	spin_unlock(&dev->adev.slock);

	return retval;
}

static snd_pcm_uframes_t snd_cx231xx_capture_pointer(struct snd_pcm_substream
						     *substream)
{
	struct cx231xx *dev;
	unsigned long flags;
	snd_pcm_uframes_t hwptr_done;

	dev = snd_pcm_substream_chip(substream);

	spin_lock_irqsave(&dev->adev.slock, flags);
	hwptr_done = dev->adev.hwptr_done_capture;
	spin_unlock_irqrestore(&dev->adev.slock, flags);

	return hwptr_done;
}

static const struct snd_pcm_ops snd_cx231xx_pcm_capture = {
	.open = snd_cx231xx_capture_open,
	.close = snd_cx231xx_pcm_close,
	.sync_stop = snd_cx231xx_sync_stop,
	.prepare = snd_cx231xx_prepare,
	.trigger = snd_cx231xx_capture_trigger,
	.pointer = snd_cx231xx_capture_pointer,
};

/* A PCM or mixer descriptor can outlive USB disconnect. */
static void cx231xx_card_free(struct snd_card *card)
{
	struct cx231xx *dev = card->private_data;

	v4l2_device_put(&dev->v4l2_dev);
}

static int cx231xx_audio_init(struct cx231xx *dev)
{
	struct cx231xx_audio *adev = &dev->adev;
	struct snd_pcm *pcm;
	struct snd_card *card;
	static int devnr;
	int err;
	struct usb_interface *uif;
	int i, isoc_pipe = 0;

	if (dev->has_alsa_audio != 1) {
		/* This device does not support the extension (in this case
		   the device is expecting the snd-usb-audio module or
		   doesn't have analog audio support at all) */
		return 0;
	}

	dev_dbg(dev->dev,
		"probing for cx231xx non standard usbaudio\n");

	err = snd_card_new(dev->dev, index[devnr], "Cx231xx Audio",
			   THIS_MODULE, 0, &card);
	if (err < 0)
		return err;

	v4l2_device_get(&dev->v4l2_dev);
	card->private_data = dev;
	card->private_free = cx231xx_card_free;
	spin_lock_init(&adev->slock);
	err = snd_pcm_new(card, "Cx231xx Audio", 0, 0, 1, &pcm);
	if (err < 0)
		goto err_free_card;

	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_CAPTURE,
			&snd_cx231xx_pcm_capture);
	snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_VMALLOC, NULL, 0, 0);
	pcm->info_flags = 0;
	pcm->private_data = dev;
	strscpy(pcm->name, "Conexant cx231xx Capture", sizeof(pcm->name));
	strscpy(card->driver, "Cx231xx-Audio", sizeof(card->driver));
	strscpy(card->shortname, "Cx231xx Audio", sizeof(card->shortname));
	strscpy(card->longname, "Conexant cx231xx Audio", sizeof(card->longname));

	INIT_WORK(&dev->wq_trigger, audio_trigger);
	INIT_DELAYED_WORK(&dev->adev.stall_work, cx231xx_audio_stall_check);
	adev->shutdown = false;
	adev->udev = dev->udev;

	/* compute alternate max packet sizes for Audio */
	uif =
	    dev->udev->actconfig->interface[dev->current_pcb_config.
					    hs_config_info[0].interface_info.
					    audio_index + 1];

	if (uif->altsetting[0].desc.bNumEndpoints < isoc_pipe + 1) {
		err = -ENODEV;
		goto err_free_card;
	}

	adev->end_point_addr =
	    uif->altsetting[0].endpoint[isoc_pipe].desc.
			bEndpointAddress;

	adev->num_alt = uif->num_altsetting;
	if (dev->USE_ISO && adev->num_alt < 2) {
		err = -ENODEV;
		goto err_free_card;
	}
	dev_info(dev->dev,
		"audio EndPoint Addr 0x%x, Alternate settings: %i\n",
		adev->end_point_addr, adev->num_alt);
	adev->alt_max_pkt_size = kmalloc_array(32, adev->num_alt, GFP_KERNEL);
	if (!adev->alt_max_pkt_size) {
		err = -ENOMEM;
		goto err_free_card;
	}

	for (i = 0; i < adev->num_alt; i++) {
		u16 tmp;

		if (uif->altsetting[i].desc.bNumEndpoints < isoc_pipe + 1) {
			err = -ENODEV;
			goto err_free_pkt_size;
		}

		tmp = le16_to_cpu(uif->altsetting[i].endpoint[isoc_pipe].desc.
				wMaxPacketSize);
		adev->alt_max_pkt_size[i] =
		    (tmp & 0x07ff) * (((tmp & 0x1800) >> 11) + 1);
		dev_dbg(dev->dev,
			"audio alternate setting %i, max size= %i\n", i,
			adev->alt_max_pkt_size[i]);
	}

	/*
	 * Programs can open the PCM from here on, so the endpoints must be
	 * known.
	 */
	err = snd_card_register(card);
	if (err < 0)
		goto err_free_pkt_size;
	adev->sndcard = card;
	return 0;

err_free_pkt_size:
	kfree(adev->alt_max_pkt_size);
err_free_card:
	snd_card_free(card);

	return err;
}

static int cx231xx_audio_fini(struct cx231xx *dev)
{
	if (dev == NULL)
		return 0;

	if (dev->has_alsa_audio != 1) {
		/* This device does not support the extension (in this case
		   the device is expecting the snd-usb-audio module or
		   doesn't have analog audio support at all) */
		return 0;
	}

	if (dev->adev.sndcard) {
		spin_lock_irq(&dev->adev.slock);
		dev->adev.shutdown = true;
		spin_unlock_irq(&dev->adev.slock);
		cx231xx_audio_stop_sync(dev);
		snd_card_free_when_closed(dev->adev.sndcard);
		kfree(dev->adev.alt_max_pkt_size);
		dev->adev.alt_max_pkt_size = NULL;
		dev->adev.sndcard = NULL;
	}

	return 0;
}

static struct cx231xx_ops audio_ops = {
	.id = CX231XX_AUDIO,
	.name = "Cx231xx Audio Extension",
	.init = cx231xx_audio_init,
	.fini = cx231xx_audio_fini,
};

static int __init cx231xx_alsa_register(void)
{
	return cx231xx_register_extension(&audio_ops);
}

static void __exit cx231xx_alsa_unregister(void)
{
	cx231xx_unregister_extension(&audio_ops);
}

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Srinivasa Deevi <srinivasa.deevi@conexant.com>");
MODULE_DESCRIPTION("Cx231xx Audio driver");

module_init(cx231xx_alsa_register);
module_exit(cx231xx_alsa_unregister);
