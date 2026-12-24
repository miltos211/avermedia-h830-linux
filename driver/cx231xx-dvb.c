// SPDX-License-Identifier: GPL-2.0-or-later
/*
 DVB device driver for cx231xx

 Copyright (C) 2008 <srinivasa.deevi at conexant dot com>
		Based on em28xx driver
 Modified 2026 for the AVerMedia H830

 */

#include "cx231xx.h"
#include "cx231xx-dvb.h"
#include "h830-ite.h"
#include "af9033.h"
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>

#include <media/dvbdev.h>
#include <media/dmxdev.h>
#include <media/dvb_demux.h>
#include <media/dvb_net.h>
#include <media/dvb_frontend.h>
#include <media/v4l2-common.h>
#include <media/tuner.h>

#include "xc5000.h"
#include "s5h1432.h"
#include "tda18271.h"
#include "s5h1411.h"
#include "lgdt3305.h"
#include "si2165.h"
#include "si2168.h"
#include "mb86a20s.h"
#include "si2157.h"
#include "lgdt3306a.h"
#include "r820t.h"
#include "mn88473.h"

MODULE_DESCRIPTION("driver for cx231xx based DVB cards");
MODULE_AUTHOR("Srinivasa Deevi <srinivasa.deevi@conexant.com>");
MODULE_LICENSE("GPL");

static unsigned int debug;
module_param(debug, int, 0644);
MODULE_PARM_DESC(debug, "enable debug messages [dvb]");

static unsigned int h830_bringup = 1;
module_param(h830_bringup, uint, 0644);
MODULE_PARM_DESC(h830_bringup,
		 "H830: power the demodulator, talk to it, download firmware");

static unsigned int ts_debug;
module_param(ts_debug, uint, 0644);
MODULE_PARM_DESC(ts_debug,
		 "H830: log TS URB status/length and sync-byte analysis");

#define H830_DEMOD_ADDR		0x1c	/* 7-bit; 0x38 is the 8-bit form */
#define H830_FIRMWARE		"dvb-demod-af9033-h830.fw"

MODULE_FIRMWARE(H830_FIRMWARE);

static void h830_dbg_init(struct cx231xx *dev);
static void h830_dbg_exit(struct cx231xx *dev);

DVB_DEFINE_MOD_OPT_ADAPTER_NR(adapter_nr);

#define CX231XX_DVB_NUM_BUFS 5
#define CX231XX_DVB_MAX_PACKETSIZE 564
#define CX231XX_DVB_MAX_PACKETS 64

/* Larger transfers leave fewer gaps for a busy host to miss. */
static unsigned int ts_packets = 256;
module_param(ts_packets, uint, 0644);
MODULE_PARM_DESC(ts_packets, "512-byte packets per bulk TS transfer, 16 to 512, from the next start on");

static struct s5h1432_config dvico_s5h1432_config = {
	.output_mode   = S5H1432_SERIAL_OUTPUT,
	.gpio          = S5H1432_GPIO_ON,
	.qam_if        = S5H1432_IF_4000,
	.vsb_if        = S5H1432_IF_4000,
	.inversion     = S5H1432_INVERSION_OFF,
	.status_mode   = S5H1432_DEMODLOCKING,
	.mpeg_timing   = S5H1432_MPEGTIMING_CONTINUOUS_NONINVERTING_CLOCK,
};

static struct tda18271_std_map cnxt_rde253s_tda18271_std_map = {
	.dvbt_6   = { .if_freq = 4000, .agc_mode = 3, .std = 4,
		      .if_lvl = 1, .rfagc_top = 0x37, },
	.dvbt_7   = { .if_freq = 4000, .agc_mode = 3, .std = 5,
		      .if_lvl = 1, .rfagc_top = 0x37, },
	.dvbt_8   = { .if_freq = 4000, .agc_mode = 3, .std = 6,
		      .if_lvl = 1, .rfagc_top = 0x37, },
};

static struct tda18271_std_map mb86a20s_tda18271_config = {
	.dvbt_6   = { .if_freq = 4000, .agc_mode = 3, .std = 4,
		      .if_lvl = 0, .rfagc_top = 0x37, },
};

/*
 * The H830 has one antenna socket, wired to the tuner's TV input. The default
 * FM entry selects the separate FM input, where only strong stations leak
 * through. The FM demodulator expects a 6.6 MHz IF.
 */
static struct tda18271_std_map h830_tda18271_std_map = {
	.fm_radio = { .if_freq = 6600, .fm_rfn = 0, .agc_mode = 3, .std = 0,
		      .if_lvl = 2, .rfagc_top = 0x2c, },
};

/*
 * The default DVB-T std_map fits: the demodulator expects a 4 MHz IF. The
 * Windows driver advertises 3.25 MHz, but programs 4.
 */
static struct tda18271_config h830_tunerconfig = {
	.std_map = &h830_tda18271_std_map,
	.gate    = TDA18271_GATE_DIGITAL,
};

static struct tda18271_config cnxt_rde253s_tunerconfig = {
	.std_map = &cnxt_rde253s_tda18271_std_map,
	.gate    = TDA18271_GATE_ANALOG,
};

static struct s5h1411_config tda18271_s5h1411_config = {
	.output_mode   = S5H1411_SERIAL_OUTPUT,
	.gpio          = S5H1411_GPIO_OFF,
	.vsb_if        = S5H1411_IF_3250,
	.qam_if        = S5H1411_IF_4000,
	.inversion     = S5H1411_INVERSION_ON,
	.status_mode   = S5H1411_DEMODLOCKING,
	.mpeg_timing   = S5H1411_MPEGTIMING_CONTINUOUS_NONINVERTING_CLOCK,
};
static struct s5h1411_config xc5000_s5h1411_config = {
	.output_mode   = S5H1411_SERIAL_OUTPUT,
	.gpio          = S5H1411_GPIO_OFF,
	.vsb_if        = S5H1411_IF_3250,
	.qam_if        = S5H1411_IF_3250,
	.inversion     = S5H1411_INVERSION_OFF,
	.status_mode   = S5H1411_DEMODLOCKING,
	.mpeg_timing   = S5H1411_MPEGTIMING_CONTINUOUS_NONINVERTING_CLOCK,
};

static struct lgdt3305_config hcw_lgdt3305_config = {
	.i2c_addr           = 0x0e,
	.mpeg_mode          = LGDT3305_MPEG_SERIAL,
	.tpclk_edge         = LGDT3305_TPCLK_FALLING_EDGE,
	.tpvalid_polarity   = LGDT3305_TP_VALID_HIGH,
	.deny_i2c_rptr      = 1,
	.spectral_inversion = 1,
	.qam_if_khz         = 4000,
	.vsb_if_khz         = 3250,
};

static struct tda18271_std_map hauppauge_tda18271_std_map = {
	.atsc_6   = { .if_freq = 3250, .agc_mode = 3, .std = 4,
		      .if_lvl = 1, .rfagc_top = 0x58, },
	.qam_6    = { .if_freq = 4000, .agc_mode = 3, .std = 5,
		      .if_lvl = 1, .rfagc_top = 0x58, },
};

static struct tda18271_config hcw_tda18271_config = {
	.std_map = &hauppauge_tda18271_std_map,
	.gate    = TDA18271_GATE_DIGITAL,
};

static const struct mb86a20s_config pv_mb86a20s_config = {
	.demod_address = 0x10,
	.is_serial = true,
};

static struct tda18271_config pv_tda18271_config = {
	.std_map = &mb86a20s_tda18271_config,
	.gate    = TDA18271_GATE_DIGITAL,
	.small_i2c = TDA18271_03_BYTE_CHUNK_INIT,
};

static const struct lgdt3306a_config hauppauge_955q_lgdt3306a_config = {
	.qam_if_khz         = 4000,
	.vsb_if_khz         = 3250,
	.spectral_inversion = 1,
	.mpeg_mode          = LGDT3306A_MPEG_SERIAL,
	.tpclk_edge         = LGDT3306A_TPCLK_RISING_EDGE,
	.tpvalid_polarity   = LGDT3306A_TP_VALID_HIGH,
	.xtalMHz            = 25,
};

static struct r820t_config astrometa_t2hybrid_r820t_config = {
	.i2c_addr		= 0x3a, /* 0x74 >> 1 */
	.xtal			= 16000000,
	.rafael_chip		= CHIP_R828D,
	.max_i2c_msg_len	= 2,
};

static inline void print_err_status(struct cx231xx *dev, int packet, int status)
{
	char *errmsg = "Unknown";

	switch (status) {
	case -ENOENT:
		errmsg = "unlinked synchronously";
		break;
	case -ECONNRESET:
		errmsg = "unlinked asynchronously";
		break;
	case -ENOSR:
		errmsg = "Buffer error (overrun)";
		break;
	case -EPIPE:
		errmsg = "Stalled (device not responding)";
		break;
	case -EOVERFLOW:
		errmsg = "Babble (bad cable?)";
		break;
	case -EPROTO:
		errmsg = "Bit-stuff error (bad cable?)";
		break;
	case -EILSEQ:
		errmsg = "CRC/Timeout (could be anything)";
		break;
	case -ETIME:
		errmsg = "Device does not respond";
		break;
	}
	if (packet < 0) {
		dev_dbg(dev->dev,
			"URB status %d [%s].\n", status, errmsg);
	} else {
		dev_dbg(dev->dev,
			"URB packet %d, status %d [%s].\n",
			packet, status, errmsg);
	}
}

/*
 * ts_debug=1. No payload: look at the bridge or the demodulator's TS port.
 * Payload but no sync: no lock, or the wrong format. There is one static copy,
 * so two sticks get mixed up.
 */
struct h830_ts_stats {
	unsigned long urbs;
	unsigned long urb_err;
	unsigned long urb_empty;
	unsigned long frames;		/* isoc frames seen (0 for bulk) */
	unsigned long frame_err;
	unsigned long frame_empty;
	unsigned long long bytes;
	unsigned long long pos;		/* stream position, for the phase test */
	unsigned long phase[188];	/* 0x47 bytes seen at each pos % 188 */
	unsigned long syncs;
	unsigned long dumps;
	int last_status;
};

static struct h830_ts_stats h830_ts;

/*
 * Isochronous frames do not start on packet boundaries, so count where 0x47
 * falls modulo 188. One bin far above the rest is real TS. Do not judge by
 * dvr0: the demux shows perfect sync even on noise.
 */
static void h830_ts_note_buf(struct cx231xx *dev, const u8 *buf, int len)
{
	int i;

	if (len <= 0)
		return;

	for (i = 0; i < len; i++) {
		if (buf[i] == 0x47) {
			h830_ts.phase[(h830_ts.pos + i) % 188]++;
			h830_ts.syncs++;
		}
	}

	h830_ts.pos += len;
	h830_ts.bytes += len;

	if (h830_ts.dumps < 4) {
		h830_ts.dumps++;
		dev_info(dev->dev, "H830 TS: buffer %d bytes\n", len);
		print_hex_dump(KERN_INFO, "H830 TS: ", DUMP_PREFIX_OFFSET,
			       16, 1, buf, min(len, 64), false);
	}
}

static void h830_ts_report(struct cx231xx *dev, const char *when)
{
	unsigned long best = 0, total = 0;
	int best_phase = -1, i;

	for (i = 0; i < 188; i++) {
		total += h830_ts.phase[i];
		if (h830_ts.phase[i] > best) {
			best = h830_ts.phase[i];
			best_phase = i;
		}
	}

	dev_info(dev->dev,
		 "H830 TS %s: %lu urbs (%lu err, %lu empty), %lu frames (%lu err, %lu empty), %llu bytes\n",
		 when, h830_ts.urbs, h830_ts.urb_err, h830_ts.urb_empty,
		 h830_ts.frames, h830_ts.frame_err, h830_ts.frame_empty,
		 h830_ts.bytes);

	dev_info(dev->dev,
		 "H830 TS %s: %lu sync bytes, best phase %d with %lu (flat %lu, ts would be %llu), last urb status %d\n",
		 when, h830_ts.syncs, best_phase, best, total / 188,
		 div_u64(h830_ts.bytes, 188), h830_ts.last_status);
}

static inline int dvb_isoc_copy(struct cx231xx *dev, struct urb *urb)
{
	int i;

	if (!dev)
		return 0;

	if (dev->state & DEV_DISCONNECTED)
		return 0;

	if (urb->status < 0) {
		print_err_status(dev, -1, urb->status);
		if (urb->status == -ENOENT)
			return 0;
	}

	if (ts_debug) {
		h830_ts.urbs++;
		h830_ts.last_status = urb->status;
		if (urb->status < 0)
			h830_ts.urb_err++;
		if (!urb->actual_length)
			h830_ts.urb_empty++;
	}

	for (i = 0; i < urb->number_of_packets; i++) {
		int status = urb->iso_frame_desc[i].status;

		if (ts_debug) {
			h830_ts.frames++;
			if (status < 0)
				h830_ts.frame_err++;
			if (!urb->iso_frame_desc[i].actual_length)
				h830_ts.frame_empty++;
		}

		if (status < 0) {
			print_err_status(dev, i, status);
			if (urb->iso_frame_desc[i].status != -EPROTO)
				continue;
		}

		if (ts_debug)
			h830_ts_note_buf(dev,
					 urb->transfer_buffer +
					urb->iso_frame_desc[i].offset,
					urb->iso_frame_desc[i].actual_length);

		dvb_dmx_swfilter(&dev->dvb->demux,
				 urb->transfer_buffer +
				urb->iso_frame_desc[i].offset,
				urb->iso_frame_desc[i].actual_length);
	}

	if (ts_debug && !(h830_ts.urbs % 512))
		h830_ts_report(dev, "running");

	return 0;
}

static inline int dvb_bulk_copy(struct cx231xx *dev, struct urb *urb)
{
	if (!dev)
		return 0;

	if (dev->state & DEV_DISCONNECTED)
		return 0;

	if (urb->status < 0) {
		print_err_status(dev, -1, urb->status);
		if (urb->status == -ENOENT)
			return 0;
	}

	if (ts_debug) {
		h830_ts.urbs++;
		h830_ts.last_status = urb->status;
		if (urb->status < 0)
			h830_ts.urb_err++;
		if (!urb->actual_length)
			h830_ts.urb_empty++;
		h830_ts_note_buf(dev, urb->transfer_buffer, urb->actual_length);
		if (!(h830_ts.urbs % 512))
			h830_ts_report(dev, "running");
	}

	/* Feed the transport payload into the kernel demux */
	dvb_dmx_swfilter(&dev->dvb->demux,
		urb->transfer_buffer, urb->actual_length);

	return 0;
}

static int start_streaming(struct cx231xx_dvb *dvb)
{
	int rc;
	struct cx231xx *dev = dvb->adapter.priv;

	if (ts_debug) {
		__le32 pwr = 0;

		memset(&h830_ts, 0, sizeof(h830_ts));

		dev_info(dev->dev,
			 "H830 TS: start, mode %s, ep %#02x, %u alts, %d packets x %d bufs\n",
			 dev->USE_ISO ? "ISO" : "BULK",
			 dev->ts1_mode.end_point_addr, dev->ts1_mode.num_alt,
			 dev->USE_ISO ? CX231XX_DVB_MAX_PACKETS :
			 clamp(ts_packets, 16U, 512U), CX231XX_DVB_NUM_BUFS);

		if (cx231xx_read_ctrl_reg(dev, VRT_GET_REGISTER, PWR_CTL_EN,
					  (u8 *)&pwr, 4) >= 0)
			dev_info(dev->dev,
				 "H830 TS: PWR_CTL_EN = %#08x, dev->mode = %d, mode_tv = %d, ts1_source = %#x\n",
				 le32_to_cpu(pwr), dev->mode, dev->mode_tv,
				 dev->current_pcb_config.ts1_source);
	}

	if (dev->USE_ISO) {
		dev_dbg(dev->dev, "DVB transfer mode is ISO.\n");
		rc = cx231xx_set_alt_setting(dev, INDEX_TS1, 5);
		if (rc < 0)
			return rc;
		if (ts_debug)
			dev_info(dev->dev,
				 "H830 TS: alt %u selected, max_pkt %u (buffer %u bytes)\n",
				 dev->ts1_mode.alt, dev->ts1_mode.max_pkt_size,
				 CX231XX_DVB_MAX_PACKETS *
				 dev->ts1_mode.max_pkt_size);
		dev->mode_tv = 1;
		rc = cx231xx_init_isoc(dev, CX231XX_DVB_MAX_PACKETS,
				       CX231XX_DVB_NUM_BUFS,
				       dev->ts1_mode.max_pkt_size,
				       dvb_isoc_copy);
		if (ts_debug)
			dev_info(dev->dev,
				 "H830 TS: cx231xx_init_isoc() = %d, ep now %#02x\n",
				 rc, dev->video_mode.end_point_addr);
		return rc;
	} else {
		dev_dbg(dev->dev, "DVB transfer mode is BULK.\n");
		rc = cx231xx_set_alt_setting(dev, INDEX_TS1, 0);
		if (rc < 0)
			return rc;
		if (ts_debug)
			dev_info(dev->dev,
				 "H830 TS: alt %u selected, max_pkt %u (buffer %u bytes)\n",
				 dev->ts1_mode.alt, dev->ts1_mode.max_pkt_size,
				 clamp(ts_packets, 16U, 512U) *
				 dev->ts1_mode.max_pkt_size);
		dev->mode_tv = 1;
		rc = cx231xx_init_bulk(dev, clamp(ts_packets, 16U, 512U),
				       CX231XX_DVB_NUM_BUFS,
				       dev->ts1_mode.max_pkt_size,
				       dvb_bulk_copy);
		if (rc == -ENOMEM && ts_packets > CX231XX_DVB_MAX_PACKETS)
			rc = cx231xx_init_bulk(dev, CX231XX_DVB_MAX_PACKETS,
					       CX231XX_DVB_NUM_BUFS,
					       dev->ts1_mode.max_pkt_size,
					       dvb_bulk_copy);
		if (ts_debug)
			dev_info(dev->dev,
				 "H830 TS: cx231xx_init_bulk() = %d, ep now %#02x\n",
				 rc, dev->video_mode.end_point_addr);
		return rc;
	}

}

static int stop_streaming(struct cx231xx_dvb *dvb)
{
	struct cx231xx *dev = dvb->adapter.priv;

	if (ts_debug)
		h830_ts_report(dev, "stop");

	if (dev->USE_ISO)
		cx231xx_uninit_isoc(dev);
	else
		cx231xx_uninit_bulk(dev);

	return 0;
}

static int cx231xx_bus_get(struct cx231xx_dvb *dvb)
{
	struct cx231xx *dev = dvb->adapter.priv;
	int ret;

	lockdep_assert_held(&dvb->lock);
	if (dvb->stopping || !dev || (READ_ONCE(dev->state) & DEV_DISCONNECTED))
		return -ENODEV;

	if (!dvb->bus_users) {
		ret = cx231xx_mode_acquire(dev, H830_MODE_DVB);
		if (ret)
			return ret;
		ret = cx231xx_set_mode(dev, CX231XX_DIGITAL_MODE);
		if (ret < 0) {
			cx231xx_mode_release(dev, H830_MODE_DVB);
			return ret;
		}
	}
	dvb->bus_users++;
	return 0;
}

static void cx231xx_bus_put(struct cx231xx_dvb *dvb)
{
	struct cx231xx *dev = dvb->adapter.priv;

	lockdep_assert_held(&dvb->lock);
	if (!dev || WARN_ON(!dvb->bus_users))
		return;
	if (!--dvb->bus_users) {
		if (!(dev->state & DEV_DISCONNECTED))
			cx231xx_set_mode(dev, CX231XX_SUSPEND);
		cx231xx_mode_release(dev, H830_MODE_DVB);
	}
}

static int start_feed(struct dvb_demux_feed *feed)
{
	struct dvb_demux *demux = feed->demux;
	struct cx231xx_dvb *dvb = demux->priv;
	struct cx231xx *dev;
	int rc, ret;

	if (!demux->dmx.frontend)
		return -EINVAL;

	mutex_lock(&dvb->lock);
	dev = dvb->adapter.priv;
	if (dvb->stopping || !dev || (READ_ONCE(dev->state) & DEV_DISCONNECTED)) {
		mutex_unlock(&dvb->lock);
		return -ENODEV;
	}
	if (dvb->nfeeds && dev->model == CX231XX_BOARD_AVERMEDIA_H830 &&
	    !dev->USE_ISO && !READ_ONCE(dev->ts_running)) {
		mutex_unlock(&dvb->lock);
		return -EIO;
	}
	if (!dvb->nfeeds) {
		ret = cx231xx_bus_get(dvb);
		if (!ret) {
			ret = start_streaming(dvb);
			if (ret < 0)
				cx231xx_bus_put(dvb);
		}
		if (ret < 0) {
			mutex_unlock(&dvb->lock);
			return ret;
		}
	}
	rc = ++dvb->nfeeds;
	mutex_unlock(&dvb->lock);
	return rc;
}

static int stop_feed(struct dvb_demux_feed *feed)
{
	struct dvb_demux *demux = feed->demux;
	struct cx231xx_dvb *dvb = demux->priv;
	int err = 0;

	mutex_lock(&dvb->lock);
	if (WARN_ON(!dvb->nfeeds)) {
		err = -EINVAL;
	} else if (!--dvb->nfeeds) {
		if (!dvb->stopping)
			err = stop_streaming(dvb);
		cx231xx_bus_put(dvb);
	}

	mutex_unlock(&dvb->lock);
	return err;
}

/* ------------------------------------------------------------------ */
static int cx231xx_dvb_bus_ctrl(struct dvb_frontend *fe, int acquire)
{
	struct cx231xx_dvb *dvb = container_of(fe->dvb, struct cx231xx_dvb,
					       adapter);
	int ret = 0;

	mutex_lock(&dvb->lock);
	if (acquire)
		ret = cx231xx_bus_get(dvb);
	else
		cx231xx_bus_put(dvb);
	mutex_unlock(&dvb->lock);
	return ret;
}

/* Late frontend closes still visit the adapter and ts_bus_ctrl(). */
static void cx231xx_disconnect_adapter(struct cx231xx_dvb *dvb)
{
	mutex_lock(&dvb->lock);
	while (dvb->bus_users)
		cx231xx_bus_put(dvb);
	dvb->adapter.priv = NULL;
	mutex_unlock(&dvb->lock);
#ifdef CONFIG_MEDIA_CONTROLLER_DVB
	mutex_lock(&dvb->adapter.mdev_lock);
	dvb->adapter.mdev = NULL;
	mutex_unlock(&dvb->adapter.mdev_lock);
#endif
	dvb_unregister_adapter(&dvb->adapter);
}

/* ------------------------------------------------------------------ */

static struct xc5000_config cnxt_rde250_tunerconfig = {
	.i2c_address = 0x61,
	.if_khz = 4000,
};
static struct xc5000_config cnxt_rdu250_tunerconfig = {
	.i2c_address = 0x61,
	.if_khz = 3250,
};

/* ------------------------------------------------------------------ */
#if 0
static int attach_xc5000(u8 addr, struct cx231xx *dev)
{

	struct dvb_frontend *fe;
	struct xc5000_config cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.i2c_adap = cx231xx_get_i2c_adap(dev, dev->board.tuner_i2c_master);
	cfg.i2c_addr = addr;

	if (!dev->dvb->frontend[0]) {
		dev_err(dev->dev, "%s/2: dvb frontend not attached. Can't attach xc5000\n",
			dev->name);
		return -EINVAL;
	}

	fe = dvb_attach(xc5000_attach, dev->dvb->frontend[0], &cfg);
	if (!fe) {
		dev_err(dev->dev, "%s/2: xc5000 attach failed\n", dev->name);
		dvb_frontend_detach(dev->dvb->frontend[0]);
		dev->dvb->frontend[0] = NULL;
		return -EINVAL;
	}

	dev_info(dev->dev, "%s/2: xc5000 attached\n", dev->name);

	return 0;
}
#endif

int cx231xx_set_analog_freq(struct cx231xx *dev, u32 freq)
{
	if (dev->dvb && dev->dvb->frontend[0]) {

		struct dvb_tuner_ops *dops = &dev->dvb->frontend[0]->ops.tuner_ops;

		if (dops->set_analog_params != NULL) {
			struct analog_parameters params;

			params.frequency = freq;
			params.std = dev->norm;
			params.mode = 0;	/* 0- Air; 1 - cable */
			/*params.audmode = ;       */

			/* Set the analog parameters to set the frequency */
			dops->set_analog_params(dev->dvb->frontend[0], &params);
		}

	}

	return 0;
}

int cx231xx_reset_analog_tuner(struct cx231xx *dev)
{
	int status = 0;

	if (dev->dvb && dev->dvb->frontend[0]) {

		struct dvb_tuner_ops *dops = &dev->dvb->frontend[0]->ops.tuner_ops;

		if (dops->init != NULL && !dev->xc_fw_load_done) {

			dev_dbg(dev->dev,
				"Reloading firmware for XC5000\n");
			status = dops->init(dev->dvb->frontend[0]);
			if (status == 0) {
				dev->xc_fw_load_done = 1;
				dev_dbg(dev->dev,
					"XC5000 firmware download completed\n");
			} else {
				dev->xc_fw_load_done = 0;
				dev_dbg(dev->dev,
					"XC5000 firmware download failed !!!\n");
			}
		}

	}

	return status;
}

/* ------------------------------------------------------------------ */

static void cx231xx_quiesce_dvb(struct cx231xx_dvb *dvb);

static int register_dvb(struct cx231xx_dvb *dvb,
			struct module *module,
			struct cx231xx *dev, struct device *device)
{
	int result;

	mutex_init(&dvb->lock);


	/* register adapter */
	result = dvb_register_adapter(&dvb->adapter, dev->name, module, device,
				      adapter_nr);
	if (result < 0) {
		dev_warn(dev->dev,
		       "%s: dvb_register_adapter failed (errno = %d)\n",
		       dev->name, result);
		if (dev->h830_demod_client)
			dvb_frontend_detach(dvb->frontend[0]);
		goto fail_adapter;
	}
	dvb_register_media_controller(&dvb->adapter, dev->media_dev);

	/* Ensure all frontends negotiate bus access */
	dvb->frontend[0]->ops.ts_bus_ctrl = cx231xx_dvb_bus_ctrl;
	if (dvb->frontend[1])
		dvb->frontend[1]->ops.ts_bus_ctrl = cx231xx_dvb_bus_ctrl;

	dvb->adapter.priv = dev;

	/* DVB core drops this reference at the final frontend put. */
	if (dev->h830_demod_client)
		cx231xx_hold_frontend(dvb);

	/* register frontend */
	result = dvb_register_frontend(&dvb->adapter, dvb->frontend[0]);
	if (result < 0) {
		dev_warn(dev->dev,
		       "%s: dvb_register_frontend failed (errno = %d)\n",
		       dev->name, result);
		goto fail_frontend0;
	}

	if (dvb->frontend[1]) {
		result = dvb_register_frontend(&dvb->adapter, dvb->frontend[1]);
		if (result < 0) {
			dev_warn(dev->dev,
				 "%s: 2nd dvb_register_frontend failed (errno = %d)\n",
				dev->name, result);
			goto fail_frontend1;
		}

		/* MFE lock */
		dvb->adapter.mfe_shared = 1;
	}

	/* register demux stuff */
	dvb->demux.dmx.capabilities =
	    DMX_TS_FILTERING | DMX_SECTION_FILTERING |
	    DMX_MEMORY_BASED_FILTERING;
	dvb->demux.priv = dvb;
	dvb->demux.filternum = 256;
	dvb->demux.feednum = 256;
	dvb->demux.start_feed = start_feed;
	dvb->demux.stop_feed = stop_feed;

	result = dvb_dmx_init(&dvb->demux);
	if (result < 0) {
		dev_warn(dev->dev,
			 "%s: dvb_dmx_init failed (errno = %d)\n",
		       dev->name, result);
		goto fail_dmx;
	}

	dvb->dmxdev.filternum = 256;
	dvb->dmxdev.demux = &dvb->demux.dmx;
	dvb->dmxdev.capabilities = 0;
	result = dvb_dmxdev_init(&dvb->dmxdev, &dvb->adapter);
	if (result < 0) {
		dev_warn(dev->dev,
			 "%s: dvb_dmxdev_init failed (errno = %d)\n",
			 dev->name, result);
		goto fail_dmxdev;
	}

	dvb->fe_hw.source = DMX_FRONTEND_0;
	result = dvb->demux.dmx.add_frontend(&dvb->demux.dmx, &dvb->fe_hw);
	if (result < 0) {
		dev_warn(dev->dev,
		       "%s: add_frontend failed (DMX_FRONTEND_0, errno = %d)\n",
		       dev->name, result);
		goto fail_fe_hw;
	}

	dvb->fe_mem.source = DMX_MEMORY_FE;
	result = dvb->demux.dmx.add_frontend(&dvb->demux.dmx, &dvb->fe_mem);
	if (result < 0) {
		dev_warn(dev->dev,
			 "%s: add_frontend failed (DMX_MEMORY_FE, errno = %d)\n",
			 dev->name, result);
		goto fail_fe_mem;
	}

	result = dvb->demux.dmx.connect_frontend(&dvb->demux.dmx, &dvb->fe_hw);
	if (result < 0) {
		dev_warn(dev->dev,
			 "%s: connect_frontend failed (errno = %d)\n",
			 dev->name, result);
		goto fail_fe_conn;
	}

	/* register network adapter */
	dvb_net_init(&dvb->adapter, &dvb->net, &dvb->demux.dmx);
	result = dvb_create_media_graph(&dvb->adapter,
					dev->tuner_type == TUNER_ABSENT);
	if (result < 0)
		goto fail_create_graph;

	return 0;

fail_create_graph:
	dvb_net_release(&dvb->net);
fail_fe_conn:
	dvb->demux.dmx.remove_frontend(&dvb->demux.dmx, &dvb->fe_mem);
fail_fe_mem:
	dvb->demux.dmx.remove_frontend(&dvb->demux.dmx, &dvb->fe_hw);
fail_fe_hw:
	cx231xx_quiesce_dvb(dvb);
	dvb_dmxdev_release(&dvb->dmxdev);
fail_dmxdev:
	dvb_dmx_release(&dvb->demux);
fail_dmx:
	if (dvb->frontend[1])
		dvb_unregister_frontend(dvb->frontend[1]);
	dvb_unregister_frontend(dvb->frontend[0]);
fail_frontend1:
	if (dvb->frontend[1])
		dvb_frontend_detach(dvb->frontend[1]);
fail_frontend0:
	dvb_frontend_detach(dvb->frontend[0]);
	cx231xx_disconnect_adapter(dvb);
fail_adapter:
	return result;
}

/* Not airtight without a fix in dvb-core: a read clears the error. */
static void cx231xx_dmxdev_wake(struct dmxdev *dmxdev)
{
	if (!mutex_trylock(&dmxdev->mutex)) {
		cx231xx_wake_filters(dmxdev, -ENODEV);
		mutex_lock(&dmxdev->mutex);
	}
	dmxdev->exit = 1;

	/*
	 * A filter may have been opened or reset meanwhile, so wake them again.
	 */
	cx231xx_signal_readers(dmxdev, -ENODEV);
	mutex_unlock(&dmxdev->mutex);
}

/*
 * Stop the USB traffic before waiting for open files. The last stop_feed still
 * needs the bus.
 */
static void cx231xx_quiesce_dvb(struct cx231xx_dvb *dvb)
{
	mutex_lock(&dvb->lock);
	dvb->stopping = true;
	if (dvb->nfeeds)
		stop_streaming(dvb);
	mutex_unlock(&dvb->lock);

	cx231xx_dmxdev_wake(&dvb->dmxdev);
}

static void unregister_dvb(struct cx231xx_dvb *dvb)
{
	cx231xx_quiesce_dvb(dvb);
	dvb_net_release(&dvb->net);
	dvb_dmxdev_release(&dvb->dmxdev);
	dvb->demux.dmx.remove_frontend(&dvb->demux.dmx, &dvb->fe_mem);
	dvb->demux.dmx.remove_frontend(&dvb->demux.dmx, &dvb->fe_hw);
	dvb_dmx_release(&dvb->demux);
	if (dvb->frontend[1])
		dvb_unregister_frontend(dvb->frontend[1]);
	dvb_unregister_frontend(dvb->frontend[0]);
	if (dvb->frontend[1])
		dvb_frontend_detach(dvb->frontend[1]);
	dvb_frontend_detach(dvb->frontend[0]);
	cx231xx_disconnect_adapter(dvb);

	/* remove I2C tuner */
	dvb_module_release(dvb->i2c_client_tuner);
	dvb->i2c_client_tuner = NULL;
	/* remove I2C demod(s) */
	dvb_module_release(dvb->i2c_client_demod[1]);
	dvb->i2c_client_demod[1] = NULL;
	dvb_module_release(dvb->i2c_client_demod[0]);
	dvb->i2c_client_demod[0] = NULL;
}

/*
 * Here the demodulator's external TS port feeds the CX231xx. Mainline only sets
 * it up in part, for a second demodulator behind an AF9035. Without these writes
 * 95% of the URBs are empty. Values and order are from a USB capture of the
 * Windows driver.
 */
static const struct { u32 reg; u8 val; } h830_ts_setup[] = {
	/*
	 * Mainline has 0x37 here for every tuner. The Windows driver writes
	 * 0x7e.
	 */
	{ 0x80f709, 0x7e },
	{ 0x80f70b, 0x2f },

	/* Purpose unknown, the Windows driver writes these five. */
	{ 0x8000ad, 0x01 },
	{ 0x8000a4, 0x3c },
	{ 0x8000ab, 0x01 },

	{ 0x80f715, 0x01 },
	{ 0x80f985, 0x01 },

	/* Statistics window: 0x2710 = 10000 packets. */
	{ 0x800039, 0x01 },
	{ 0x80003a, 0x10 },
	{ 0x80003b, 0x27 },

	{ 0x80f70d, 0x01 },
};

/*
 * Found by bisecting the Windows driver's sequence: only I2C_DEMOD_EN and
 * PWR_RESETOUT_EN matter. No GPIO is needed, nor PWR_DEMOD_EN: that rail is
 * always on.
 */
static int h830_demod_power(struct cx231xx *dev)
{
	__le32 pwr_wire;
	u32 pwr;
	int ret;

	ret = cx231xx_read_ctrl_reg(dev, VRT_GET_REGISTER, PWR_CTL_EN,
				    (u8 *)&pwr_wire, 4);
	if (ret < 0)
		return ret;
	pwr = le32_to_cpu(pwr_wire) | I2C_DEMOD_EN | PWR_RESETOUT_EN;
	pwr_wire = cpu_to_le32(pwr);
	ret = cx231xx_write_ctrl_reg(dev, VRT_SET_REGISTER, PWR_CTL_EN,
				     (u8 *)&pwr_wire, 4);
	if (ret < 0)
		return ret;
	msleep(60);

	return 0;
}

static int h830_demod_boot(struct cx231xx *dev, struct h830_ite *ite)
{
	const struct firmware *fw = NULL;
	static const u8 one = 1, zero[2];
	u8 val = 0;
	int ret;

	/* Clock strap: 2 on this board, 20.48 MHz. */
	ret = h830_ite_rd_regs(ite, 0x00d800, &val, 1);
	if (ret) {
		dev_warn(dev->dev, "H830: demodulator did not answer (%d)\n",
			 ret);
		return ret;
	}
	if ((val & 0x0f) != 2) {
		dev_err(dev->dev, "H830: unsupported clock strap %#x\n",
			val & 0x0f);
		return -ENODEV;
	}
	dev_info(dev->dev, "H830: demodulator alive, clock strap 0x2 (20480000 Hz)\n");

	ret = request_firmware(&fw, H830_FIRMWARE, dev->dev);
	if (ret) {
		dev_err(dev->dev, "H830: loading %s failed (%d)\n",
			H830_FIRMWARE, ret);
		return ret;
	}
	ret = h830_ite_download_fw(ite, fw->data, fw->size);
	release_firmware(fw);
	if (ret)
		return ret;

	/*
	 * af9033_probe() puts the chip to sleep. It falls asleep inside a gain
	 * loop with the statistics timer off, and signal strength, C/N and the
	 * error counters then stay at zero. Skip the loop, as af9033_init()
	 * does later.
	 *
	 * 0x00434d is added to the signal strength. The firmware leaves it
	 * random for this tuner.
	 */
	ret = h830_ite_wr_regs(ite, 0x8000b3, &one, 1);
	if (!ret)
		ret = h830_ite_wr_regs(ite, 0x00434d, zero, sizeof(zero));
	if (ret)
		dev_warn(dev->dev, "H830: no signal statistics (%d)\n", ret);

	return 0;
}

/*
 * The demodulator can stop answering for good: every read returns the same
 * leftover bytes. Only a reset and a new firmware load help. Returns 0 only if
 * the chip was dead and is back.
 */
#define H830_REVIVE_PAUSE_MS	30000

static int h830_demod_revive(struct cx231xx *dev, struct dvb_frontend *fe)
{
	u8 val;
	int ret, i;

	if (!dev->h830_ite || (READ_ONCE(dev->state) & DEV_DISCONNECTED))
		return -ENODEV;

	/* One lost exchange is no reason for a reset, so ask again first. */
	for (i = 0; i < 3; i++) {
		ret = h830_ite_rd_regs(dev->h830_ite, 0x0083e9, &val, 1);
		if (!ret)
			return -EAGAIN;
		if (ret == -ENODEV)
			return ret;
		msleep(20);
	}

	/* The download takes seconds. Do not repeat it on every retune. */
	if (dev->h830_revive_failed &&
	    time_before(jiffies, dev->h830_revive_next))
		return -ETIMEDOUT;

	dev_warn(dev->dev, "H830: TV chip stopped answering, restarting it\n");
	cx231xx_demod_reset(dev);
	ret = h830_demod_power(dev);
	if (ret >= 0)
		ret = h830_demod_boot(dev, dev->h830_ite);
	if (!ret && fe->ops.sleep)
		ret = fe->ops.sleep(fe);

	dev->h830_revive_failed = ret != 0;
	dev->h830_revive_next = jiffies +
				msecs_to_jiffies(H830_REVIVE_PAUSE_MS);
	if (ret)
		dev_err(dev->dev, "H830: TV chip did not come back (%d)\n", ret);
	else
		dev_info(dev->dev, "H830: TV chip is back\n");

	return ret;
}

static int h830_fe_setup(struct dvb_frontend *fe)
{
	struct cx231xx *dev = fe->dvb->priv;
	int ret, i;

	/* af9033's own init first: these registers build on it. */
	if (dev->h830_fe_init) {
		ret = dev->h830_fe_init(fe);
		if (ret)
			return ret;
	}

	if (!dev->h830_ite)
		return 0;

	for (i = 0; i < ARRAY_SIZE(h830_ts_setup); i++) {
		u8 val = h830_ts_setup[i].val;

		ret = h830_ite_wr_regs(dev->h830_ite,
				       h830_ts_setup[i].reg, &val, 1);
		if (ret) {
			dev_warn(dev->dev,
				 "H830: TS setup write %#08x failed (%d)\n",
				 h830_ts_setup[i].reg, ret);
			return ret;
		}
	}

	if (ts_debug)
		dev_info(dev->dev, "H830: TS output setup written\n");

	return 0;
}

static int h830_fe_init(struct dvb_frontend *fe)
{
	struct cx231xx *dev = fe->dvb->priv;
	int ret;

	ret = h830_fe_setup(fe);
	if (ret && !h830_demod_revive(dev, fe))
		ret = h830_fe_setup(fe);

	return ret;
}

/*
 * The frontend thread outlives the last close, and dvb_frontend_release() does
 * not wait for it. By the time it puts the tuner to sleep, the radio may be
 * using it. So ignore DVB once somebody else owns the tuner.
 */
static int h830_tuner_guard(struct dvb_frontend *fe,
			    int (*op)(struct dvb_frontend *fe))
{
	struct cx231xx *dev = fe->dvb->priv;
	enum h830_mode mode;
	int ret = -EBUSY;

	mutex_lock(&dev->tuner_lock);
	mutex_lock(&dev->mode_lock);
	mode = dev->mode_active;
	mutex_unlock(&dev->mode_lock);
	if (mode == H830_MODE_IDLE || mode == H830_MODE_DVB)
		ret = op(fe);
	mutex_unlock(&dev->tuner_lock);

	return ret;
}

static int h830_tuner_init(struct dvb_frontend *fe)
{
	struct cx231xx *dev = fe->dvb->priv;

	return h830_tuner_guard(fe, dev->h830_tuner_init);
}

static int h830_tuner_sleep(struct dvb_frontend *fe)
{
	struct cx231xx *dev = fe->dvb->priv;

	return h830_tuner_guard(fe, dev->h830_tuner_sleep);
}

static int h830_tuner_set_params(struct dvb_frontend *fe)
{
	struct cx231xx *dev = fe->dvb->priv;

	return h830_tuner_guard(fe, dev->h830_tuner_set_params);
}

static void h830_guard_tuner(struct cx231xx *dev, struct dvb_frontend *fe)
{
	struct dvb_tuner_ops *ops = &fe->ops.tuner_ops;

	dev->h830_tuner_init = ops->init;
	dev->h830_tuner_sleep = ops->sleep;
	dev->h830_tuner_set_params = ops->set_params;
	ops->init = h830_tuner_init;
	ops->sleep = h830_tuner_sleep;
	ops->set_params = h830_tuner_set_params;
}

static int h830_fe_set_frontend(struct dvb_frontend *fe)
{
	struct cx231xx *dev = fe->dvb->priv;
	int ret;

	ret = dev->h830_fe_set_frontend(fe);
	/* These come from the request itself, not from the chip. */
	if (!ret || ret == -EINVAL)
		return ret;
	if (h830_demod_revive(dev, fe) || h830_fe_setup(fe))
		return ret;

	return dev->h830_fe_set_frontend(fe);
}

static int h830_demod_bringup(struct cx231xx *dev)
{
	struct i2c_board_info info;
	struct i2c_client *client;
	struct i2c_adapter *adap;
	struct h830_ite *ite;
	u8 val = 0;
	int ret, try;

	ret = h830_demod_power(dev);
	if (ret < 0)
		return ret;

	/*
	 * The EEPROM shares this master behind a switch. Going through the
	 * switched adapter puts it in the right position on every transfer.
	 */
	adap = cx231xx_get_i2c_adap(dev, I2C_1_MUX_3);
	if (!adap)
		return -ENODEV;

	ite = h830_ite_create(adap, H830_DEMOD_ADDR, dev->dev);
	if (!ite)
		return -ENOMEM;

	ret = h830_demod_boot(dev, ite);
	if (ret)
		goto out;

	ret = h830_ite_rd_regs(ite, 0x0083e9, &val, 1);
	if (!ret)
		dev_info(dev->dev, "H830: post-boot read ok (%#x)\n", val);

	memset(&dev->h830_af9033_cfg, 0, sizeof(dev->h830_af9033_cfg));
	dev->h830_af9033_cfg.clock = 20480000;
	dev->h830_af9033_cfg.adc_multiplier = AF9033_ADC_MULTIPLIER_2X;
	dev->h830_af9033_cfg.tuner = AF9033_TUNER_TDA18271;
	dev->h830_af9033_cfg.ts_mode = AF9033_TS_MODE_SERIAL;
	dev->h830_af9033_cfg.spec_inv = 1;
	dev->h830_af9033_cfg.unreliable_stats = 1;
	dev->h830_af9033_cfg.fe = &dev->dvb->frontend[0];

	memset(&info, 0, sizeof(info));
	strscpy(info.type, "af9033", sizeof(info.type));
	info.addr = H830_DEMOD_ADDR;
	info.platform_data = &dev->h830_af9033_cfg;

	request_module("af9033");
	/*
	 * One failed exchange makes the af9033 probe give up, and that costs FM
	 * too. Seen with -EIO on a healthy stick.
	 */
	for (try = 1; try <= 3; try++) {
		struct module *owner;

		dev->dvb->frontend[0] = NULL;
		client = i2c_new_client_device(h830_ite_get_adapter(ite), &info);
		if (IS_ERR(client)) {
			ret = PTR_ERR(client);
			goto out;
		}

		/*
		 * Keep af9033 from being unloaded between the check and
		 * try_module_get().
		 */
		device_lock(&client->dev);
		if (i2c_client_has_driver(client) && dev->dvb->frontend[0]) {
			owner = client->dev.driver->owner;
			if (try_module_get(owner)) {
				dev->dvb->h830_demod_owner = owner;
				device_unlock(&client->dev);
				break;
			}
		}
		device_unlock(&client->dev);
		i2c_unregister_device(client);
		dev_warn(dev->dev, "H830: af9033 did not bind (try %d)\n", try);
		if (try == 3) {
			ret = -ENODEV;
			goto out;
		}
		msleep(50);
	}

	dev->h830_demod_client = client;
	dev->h830_ite = ite;

	if (dev->dvb->frontend[0]) {
		struct cx231xx_dvb *dvb = dev->dvb;

		dvb->h830_fe.ops = dvb->frontend[0]->ops;
		dvb->h830_fe.demodulator_priv = dvb->frontend[0]->demodulator_priv;
		dvb->frontend[0] = &dvb->h830_fe;
		dev->h830_fe_init = dvb->frontend[0]->ops.init;
		dev->dvb->frontend[0]->ops.init = h830_fe_init;
		dev->h830_fe_set_frontend = dvb->frontend[0]->ops.set_frontend;
		dvb->frontend[0]->ops.set_frontend = h830_fe_set_frontend;
		dev_info(dev->dev, "H830: TS output setup hooked onto fe init\n");
	}

	dev_info(dev->dev, "H830: af9033 frontend attached\n");
	return 0;

out:
	/* Probe may have published this pointer before binding failed. */
	dev->dvb->frontend[0] = NULL;
	h830_ite_destroy(ite);
	return ret;
}

/*
 * debugfs, in /sys/kernel/debug/h830/<dev>/:
 *
 * registers  labelled dump
 * reg        echo 'r 0x800032 7' > reg ; cat reg
 *            echo 'w 0x800039 01' > reg
 *            echo dead > reg    (holds the chip in reset)
 * audio      the FM audio path
 */

static struct dentry *h830_dbg_root;

static const struct {
	u32 reg;
	int len;
	const char *name;
} h830_dbg_regs[] = {
	{ 0x80f5a9, 1, "TPS lock          (-> SIGNAL|CARRIER|VITERBI)" },
	{ 0x80f999, 1, "full lock         (-> +SYNC|LOCK, latched)" },
	{ 0x800032, 7, "statistics block  (abort, bit errors, packets)" },
	{ 0x800039, 1, "stats arm" },
	{ 0x80003a, 1, "stats window low" },
	{ 0x80003b, 1, "stats window high" },
	{ 0x80002c, 3, "raw SNR           (af9033 CNR source)" },
	{ 0x80004a, 1, "strength          (af9033 is_af9035 source)" },
	{ 0x8000f7, 1, "strength          (af9033 non-af9035 source)" },
	{ 0x800045, 1, "polled by Windows" },
	{ 0x800047, 1, "polled by Windows (latched?)" },
	{ 0x800048, 1, "polled by Windows (read 0x64 under lock)" },
	{ 0x800049, 1, "polled by Windows" },
};

static int h830_dbg_registers_show(struct seq_file *m, void *unused)
{
	struct cx231xx *dev = m->private;
	int i, j, ret;
	u8 buf[8];

	if (!dev->h830_ite) {
		seq_puts(m, "demodulator not present\n");
		return 0;
	}

	for (i = 0; i < ARRAY_SIZE(h830_dbg_regs); i++) {
		ret = h830_ite_rd_regs(dev->h830_ite, h830_dbg_regs[i].reg,
				       buf, h830_dbg_regs[i].len);
		if (ret) {
			seq_printf(m, "%#08x  <read failed: %d>  %s\n",
				   h830_dbg_regs[i].reg, ret,
				   h830_dbg_regs[i].name);
			continue;
		}
		seq_printf(m, "%#08x  ", h830_dbg_regs[i].reg);
		for (j = 0; j < h830_dbg_regs[i].len; j++)
			seq_printf(m, "%02x ", buf[j]);
		for (; j < 7; j++)
			seq_puts(m, "   ");
		seq_printf(m, " %s\n", h830_dbg_regs[i].name);

		if (h830_dbg_regs[i].reg == 0x800032) {
			seq_printf(m,
				   "          -> abort_packet_count %u, rsd_bit_err_count %u, rsd_packet_count %u\n",
				   (buf[1] << 8) | buf[0],
				   (buf[4] << 16) | (buf[3] << 8) | buf[2],
				   (buf[6] << 8) | buf[5]);
		}
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(h830_dbg_registers);

static ssize_t h830_dbg_reg_read(struct file *file, char __user *ubuf,
				 size_t count, loff_t *ppos)
{
	struct cx231xx *dev = file->private_data;

	return simple_read_from_buffer(ubuf, count, ppos, dev->h830_dbg_out,
				       dev->h830_dbg_len);
}

static ssize_t h830_dbg_reg_write(struct file *file, const char __user *ubuf,
				  size_t count, loff_t *ppos)
{
	struct cx231xx *dev = file->private_data;
	char kbuf[128], *p, *tok;
	u8 val[16];
	u32 reg;
	int ret, n, len;

	if (count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = strim(kbuf);

	/*
	 * 'vr' and 'vw' reach the A/V core, where the audio registers live.
	 * They work without a demodulator.
	 */
	if (*p == 'v') {
		u32 vval;

		p++;
		if (*p != 'r' && *p != 'w')
			return -EINVAL;
		ret = (*p == 'w');
		p++;

		tok = strsep(&p, " \t");
		while (tok && !*tok)
			tok = strsep(&p, " \t");
		if (!tok || kstrtou32(tok, 0, &reg))
			return -EINVAL;
		if (reg > 0xffff)
			return -EINVAL;

		if (ret) {
			tok = strsep(&p, " \t");
			while (tok && !*tok)
				tok = strsep(&p, " \t");
			if (!tok || kstrtou32(tok, 16, &vval))
				return -EINVAL;
			ret = cx231xx_vid_blk_write_word(dev, reg, vval);
			dev->h830_dbg_len = scnprintf(dev->h830_dbg_out,
					sizeof(dev->h830_dbg_out),
					"vid_blk %#06x <- %08x: %s (%d)\n",
					reg, vval, ret < 0 ? "failed" : "ok",
					ret);
			return count;
		}

		ret = cx231xx_vid_blk_read_word(dev, reg, &vval);
		if (ret < 0)
			dev->h830_dbg_len = scnprintf(dev->h830_dbg_out,
					sizeof(dev->h830_dbg_out),
					"vid_blk %#06x read failed: %d\n",
					reg, ret);
		else
			dev->h830_dbg_len = scnprintf(dev->h830_dbg_out,
					sizeof(dev->h830_dbg_out),
					"vid_blk %#06x: %08x\n", reg, vval);
		return count;
	}

	if (!dev->h830_ite)
		return -ENODEV;

	if (!strcmp(p, "dead")) {
		__le32 wire;

		ret = cx231xx_read_ctrl_reg(dev, VRT_GET_REGISTER, PWR_CTL_EN,
					    (u8 *)&wire, 4);
		if (ret < 0)
			return ret;
		wire &= ~cpu_to_le32(PWR_RESETOUT_EN);
		ret = cx231xx_write_ctrl_reg(dev, VRT_SET_REGISTER, PWR_CTL_EN,
					     (u8 *)&wire, 4);
		return ret < 0 ? ret : count;
	}

	if (*p == 'r') {
		p++;
		tok = strsep(&p, " \t");
		while (tok && !*tok)
			tok = strsep(&p, " \t");
		if (!tok || kstrtou32(tok, 0, &reg))
			return -EINVAL;

		len = 1;
		tok = strsep(&p, " \t");
		while (tok && !*tok)
			tok = strsep(&p, " \t");
		if (tok && kstrtoint(tok, 0, &len))
			return -EINVAL;

		if (len < 1 || len > (int)sizeof(val))
			return -EINVAL;
		ret = h830_ite_rd_regs(dev->h830_ite, reg, val, len);
		if (ret) {
			dev->h830_dbg_len = scnprintf(dev->h830_dbg_out, sizeof(dev->h830_dbg_out),
					    "%#08x read failed: %d\n", reg, ret);
			return count;
		}
		n = scnprintf(dev->h830_dbg_out, sizeof(dev->h830_dbg_out), "%#08x:", reg);
		for (ret = 0; ret < len; ret++)
			n += scnprintf(dev->h830_dbg_out + n,
				       sizeof(dev->h830_dbg_out) - n,
				       " %02x", val[ret]);
		n += scnprintf(dev->h830_dbg_out + n,
			       sizeof(dev->h830_dbg_out) - n, "\n");
		dev->h830_dbg_len = n;
		return count;
	}

	if (*p == 'w') {
		p++;
		tok = strsep(&p, " \t");
		while (tok && !*tok)
			tok = strsep(&p, " \t");
		if (!tok || kstrtou32(tok, 0, &reg))
			return -EINVAL;
		len = 0;
		while ((tok = strsep(&p, " \t")) && len < sizeof(val)) {
			if (!*tok)
				continue;
			if (kstrtou8(tok, 16, &val[len]))
				return -EINVAL;
			len++;
		}
		if (!len)
			return -EINVAL;
		ret = h830_ite_wr_regs(dev->h830_ite, reg, val, len);
		dev->h830_dbg_len = scnprintf(dev->h830_dbg_out, sizeof(dev->h830_dbg_out),
				    "%#08x write %d byte(s): %s\n", reg, len,
				    ret ? "failed" : "ok");
		return ret ? ret : count;
	}

	return -EINVAL;
}

static const struct file_operations h830_dbg_reg_fops = {
	.owner   = THIS_MODULE,
	.open    = simple_open,
	.read    = h830_dbg_reg_read,
	.write   = h830_dbg_reg_write,
	.llseek  = default_llseek,
};

static const struct {
	u16 reg;
	const char *name;
} h830_dbg_aud_regs[] = {
	{ 0x800, "DL_CTL" },
	{ 0x804, "STD_DET_STATUS" },
	{ 0x808, "STD_DET_CTL" },
	{ 0x80c, "DW8051_INT" },
	{ 0x810, "GENERAL_CTL" },
	{ 0x818, "IF_SRC_CTL" },
	{ 0x81c, "ANALOG_DEMOD_CTL" },
	{ 0x820, "ROT_FREQ_CTL" },
	{ 0x824, "FM_CTL" },
	{ 0x828, "LPF_PDF_CTL" },
	{ 0x8cc, "DEMATRIX_CTL" },
	{ 0x8d4, "PATH1_VOL_CTL" },
	{ 0x8f8, "SRC1_CTL" },
	{ 0x8fc, "SRC2_CTL" },
	{ 0x900, "SRC3_CTL" },
	{ 0x914, "I2S_IN_CTL" },
	{ 0x918, "I2S_OUT_CTL" },
	{ 0x9c4, "AUTOCONFIG_REG" },
};

static int h830_dbg_audio_show(struct seq_file *m, void *v)
{
	struct cx231xx *dev = m->private;
	u32 val, status = 0, det_ctl = 0, int_reg = 0, gen_ctl = 0;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(h830_dbg_aud_regs); i++) {
		ret = cx231xx_vid_blk_read_word(dev, h830_dbg_aud_regs[i].reg,
						&val);
		/* cx231xx_read_i2c_data() returns the byte count, not 0. */
		if (ret < 0) {
			seq_printf(m, "%#05x  read failed: %d  %s\n",
				   h830_dbg_aud_regs[i].reg, ret,
				   h830_dbg_aud_regs[i].name);
			continue;
		}
		seq_printf(m, "%#05x  %08x  %s\n", h830_dbg_aud_regs[i].reg,
			   val, h830_dbg_aud_regs[i].name);

		if (h830_dbg_aud_regs[i].reg == 0x804)
			status = val;
		else if (h830_dbg_aud_regs[i].reg == 0x808)
			det_ctl = val;
		else if (h830_dbg_aud_regs[i].reg == 0x80c)
			int_reg = val;
		else if (h830_dbg_aud_regs[i].reg == 0x810)
			gen_ctl = val;
	}

	/* Encoding unknown, so print the raw fields. */
	seq_puts(m, "\n");
	seq_printf(m, "mod_det_status  0=%#04x 1=%#04x   spare 0=%#04x 1=%#04x\n",
		   status & 0xff, (status >> 8) & 0xff,
		   (status >> 16) & 0xff, (status >> 24) & 0xff);
	seq_printf(m, "aud_config      %#04x\n", det_ctl & 0xff);
	seq_printf(m, "pref_dec_mode   %#04x\n", (det_ctl >> 8) & 0xff);
	seq_printf(m, "video_present   %u\n", !!(det_ctl & 0x00100000));
	seq_printf(m, "rds_ready       %u  (int %u)\n",
		   !!(int_reg & 0x20000000), !!(gen_ctl & 0x80000000));
	seq_printf(m, "fw_loaded       %d  (is_fw_load: 0 means audio_trigger will reload)\n",
		   is_fw_load(dev));
	seq_printf(m, "active_mode     %u  (0=not set 1=radio 2=TV)\n", dev->active_mode);
	seq_printf(m, "configured      analog=%u radio=%u\n",
		   dev->analog_configured, dev->radio_configured);

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(h830_dbg_audio);

static void h830_dbg_init(struct cx231xx *dev)
{
	if (!dev->h830_ite)
		return;

	dev->h830_dbg_dir = debugfs_create_dir(dev_name(dev->dev),
					       h830_dbg_root);
	debugfs_create_file("registers", 0400, dev->h830_dbg_dir, dev,
			    &h830_dbg_registers_fops);
	debugfs_create_file("reg", 0600, dev->h830_dbg_dir, dev,
			    &h830_dbg_reg_fops);
	debugfs_create_file("audio", 0400, dev->h830_dbg_dir, dev,
			    &h830_dbg_audio_fops);
}

static void h830_dbg_exit(struct cx231xx *dev)
{
	debugfs_remove_recursive(dev->h830_dbg_dir);
	dev->h830_dbg_dir = NULL;
}

static void h830_demod_teardown(struct cx231xx *dev)
{
	if (dev->h830_demod_client) {
		i2c_unregister_device(dev->h830_demod_client);
		dev->h830_demod_client = NULL;
		module_put(dev->dvb->h830_demod_owner);
		dev->dvb->h830_demod_owner = NULL;
	}

	if (dev->h830_ite) {
		h830_ite_destroy(dev->h830_ite);
		dev->h830_ite = NULL;
	}
}

static int dvb_init(struct cx231xx *dev)
{
	int result;
	struct cx231xx_dvb *dvb;
	struct i2c_adapter *tuner_i2c;
	struct i2c_adapter *demod_i2c;
	struct i2c_client *client;
	struct i2c_adapter *adapter;

	if (!dev->board.has_dvb) {
		/* This device does not support the extension */
		return 0;
	}

	dvb = kzalloc(sizeof(struct cx231xx_dvb), GFP_KERNEL);

	if (dvb == NULL) {
		dev_info(dev->dev,
			 "cx231xx_dvb: memory allocation failed\n");
		return -ENOMEM;
	}
	kref_init(&dvb->ref);
	mutex_lock(&dev->lock);
	if (dev->state & DEV_DISCONNECTED) {
		result = -ENODEV;
		goto out_put;
	}
	/* A late module load must not reset an active analog session. */
	if (dev->model == CX231XX_BOARD_AVERMEDIA_H830 &&
	    (dev->analog_configured || dev->adev.users)) {
		dev_warn(dev->dev, "H830: analog busy, skipping DVB attach\n");
		result = -EBUSY;
		goto out_put;
	}
	dev->dvb = dvb;
	dev->cx231xx_set_analog_freq = cx231xx_set_analog_freq;
	dev->cx231xx_reset_analog_tuner = cx231xx_reset_analog_tuner;

	tuner_i2c = cx231xx_get_i2c_adap(dev, dev->board.tuner_i2c_master);
	demod_i2c = cx231xx_get_i2c_adap(dev, dev->board.demod_i2c_master);
	if (dev->model == CX231XX_BOARD_AVERMEDIA_H830)
		cx231xx_set_mode(dev, CX231XX_SUSPEND);
	result = cx231xx_set_mode(dev, CX231XX_DIGITAL_MODE);
	if (result < 0 && dev->model == CX231XX_BOARD_AVERMEDIA_H830)
		goto out_free;
	cx231xx_demod_reset(dev);

	if (h830_bringup && dev->model == CX231XX_BOARD_AVERMEDIA_H830) {
		result = h830_demod_bringup(dev);
		if (result < 0) {
			dev_warn(dev->dev, "H830: demodulator bring-up failed (%d)\n",
				 result);
			goto out_free;
		}
	}

	/* init frontend */
	switch (dev->model) {
	case CX231XX_BOARD_CNXT_CARRAERA:
	case CX231XX_BOARD_CNXT_RDE_250:

		dev->dvb->frontend[0] = dvb_attach(s5h1432_attach,
					&dvico_s5h1432_config,
					demod_i2c);

		if (!dev->dvb->frontend[0]) {
			dev_err(dev->dev,
				"Failed to attach s5h1432 front end\n");
			result = -EINVAL;
			goto out_free;
		}

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		if (!dvb_attach(xc5000_attach, dev->dvb->frontend[0],
			       tuner_i2c,
			       &cnxt_rde250_tunerconfig)) {
			result = -EINVAL;
			goto out_free;
		}

		break;
	case CX231XX_BOARD_CNXT_SHELBY:
	case CX231XX_BOARD_CNXT_RDU_250:

		dev->dvb->frontend[0] = dvb_attach(s5h1411_attach,
					       &xc5000_s5h1411_config,
					       demod_i2c);

		if (!dev->dvb->frontend[0]) {
			dev_err(dev->dev,
				"Failed to attach s5h1411 front end\n");
			result = -EINVAL;
			goto out_free;
		}

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		if (!dvb_attach(xc5000_attach, dev->dvb->frontend[0],
			       tuner_i2c,
			       &cnxt_rdu250_tunerconfig)) {
			result = -EINVAL;
			goto out_free;
		}
		break;
	case CX231XX_BOARD_CNXT_RDE_253S:

		dev->dvb->frontend[0] = dvb_attach(s5h1432_attach,
					&dvico_s5h1432_config,
					demod_i2c);

		if (!dev->dvb->frontend[0]) {
			dev_err(dev->dev,
				"Failed to attach s5h1432 front end\n");
			result = -EINVAL;
			goto out_free;
		}

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		if (!dvb_attach(tda18271_attach, dev->dvb->frontend[0],
			       dev->board.tuner_addr, tuner_i2c,
			       &cnxt_rde253s_tunerconfig)) {
			result = -EINVAL;
			goto out_free;
		}
		break;
	case CX231XX_BOARD_CNXT_RDU_253S:
	case CX231XX_BOARD_KWORLD_UB445_USB_HYBRID:

		dev->dvb->frontend[0] = dvb_attach(s5h1411_attach,
					       &tda18271_s5h1411_config,
					       demod_i2c);

		if (!dev->dvb->frontend[0]) {
			dev_err(dev->dev,
				"Failed to attach s5h1411 front end\n");
			result = -EINVAL;
			goto out_free;
		}

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		if (!dvb_attach(tda18271_attach, dev->dvb->frontend[0],
			       dev->board.tuner_addr, tuner_i2c,
			       &cnxt_rde253s_tunerconfig)) {
			result = -EINVAL;
			goto out_free;
		}
		break;
	case CX231XX_BOARD_HAUPPAUGE_EXETER:

		dev_info(dev->dev,
			 "%s: looking for tuner / demod on i2c bus: %d\n",
		       __func__, i2c_adapter_id(tuner_i2c));

		dev->dvb->frontend[0] = dvb_attach(lgdt3305_attach,
						&hcw_lgdt3305_config,
						demod_i2c);

		if (!dev->dvb->frontend[0]) {
			dev_err(dev->dev,
				"Failed to attach LG3305 front end\n");
			result = -EINVAL;
			goto out_free;
		}

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		dvb_attach(tda18271_attach, dev->dvb->frontend[0],
			   dev->board.tuner_addr, tuner_i2c,
			   &hcw_tda18271_config);
		break;

	case CX231XX_BOARD_HAUPPAUGE_930C_HD_1113xx:
	{
		struct si2165_platform_data si2165_pdata = {};

		/* attach demod */
		si2165_pdata.fe = &dev->dvb->frontend[0];
		si2165_pdata.chip_mode = SI2165_MODE_PLL_XTAL;
		si2165_pdata.ref_freq_hz = 16000000;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2165", NULL, demod_i2c,
						dev->board.demod_addr,
						&si2165_pdata);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;

		dev->dvb->frontend[0]->ops.i2c_gate_ctrl = NULL;

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		dvb_attach(tda18271_attach, dev->dvb->frontend[0],
			dev->board.tuner_addr, tuner_i2c,
			&hcw_tda18271_config);

		dev->cx231xx_reset_analog_tuner = NULL;
		break;
	}
	case CX231XX_BOARD_HAUPPAUGE_930C_HD_1114xx:
	{
		struct si2165_platform_data si2165_pdata = {};
		struct si2157_config si2157_config = {};

		/* attach demod */
		si2165_pdata.fe = &dev->dvb->frontend[0];
		si2165_pdata.chip_mode = SI2165_MODE_PLL_EXT;
		si2165_pdata.ref_freq_hz = 24000000;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2165", NULL, demod_i2c,
						dev->board.demod_addr,
						&si2165_pdata);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;

		dev->dvb->frontend[0]->ops.i2c_gate_ctrl = NULL;

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		/* attach tuner */
		si2157_config.fe = dev->dvb->frontend[0];
#ifdef CONFIG_MEDIA_CONTROLLER_DVB
		si2157_config.mdev = dev->media_dev;
#endif
		si2157_config.if_port = 1;
		si2157_config.inversion = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2157", NULL, tuner_i2c,
						dev->board.tuner_addr,
						&si2157_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dev->cx231xx_reset_analog_tuner = NULL;

		dev->dvb->i2c_client_tuner = client;
		break;
	}
	case CX231XX_BOARD_HAUPPAUGE_955Q:
	{
		struct si2157_config si2157_config = {};
		struct lgdt3306a_config lgdt3306a_config = {};

		lgdt3306a_config = hauppauge_955q_lgdt3306a_config;
		lgdt3306a_config.fe = &dev->dvb->frontend[0];
		lgdt3306a_config.i2c_adapter = &adapter;

		/* perform probe/init/attach */
		client = dvb_module_probe("lgdt3306a", NULL, demod_i2c,
						dev->board.demod_addr,
						&lgdt3306a_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;

		dev->dvb->frontend[0]->ops.i2c_gate_ctrl = NULL;

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		/* attach tuner */
		si2157_config.fe = dev->dvb->frontend[0];
#ifdef CONFIG_MEDIA_CONTROLLER_DVB
		si2157_config.mdev = dev->media_dev;
#endif
		si2157_config.if_port = 1;
		si2157_config.inversion = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2157", NULL, tuner_i2c,
						dev->board.tuner_addr,
						&si2157_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dev->cx231xx_reset_analog_tuner = NULL;

		dev->dvb->i2c_client_tuner = client;
		break;
	}
	case CX231XX_BOARD_PV_PLAYTV_USB_HYBRID:
	case CX231XX_BOARD_KWORLD_UB430_USB_HYBRID:

		dev_info(dev->dev,
			 "%s: looking for demod on i2c bus: %d\n",
			 __func__, i2c_adapter_id(tuner_i2c));

		dev->dvb->frontend[0] = dvb_attach(mb86a20s_attach,
						&pv_mb86a20s_config,
						demod_i2c);

		if (!dev->dvb->frontend[0]) {
			dev_err(dev->dev,
				"Failed to attach mb86a20s demod\n");
			result = -EINVAL;
			goto out_free;
		}

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		dvb_attach(tda18271_attach, dev->dvb->frontend[0],
			   dev->board.tuner_addr, tuner_i2c,
			   &pv_tda18271_config);
		break;

	case CX231XX_BOARD_EVROMEDIA_FULL_HYBRID_FULLHD:
	{
		struct si2157_config si2157_config = {};
		struct si2168_config si2168_config = {};

		/* attach demodulator chip */
		si2168_config.ts_mode = SI2168_TS_SERIAL; /* from *.inf file */
		si2168_config.fe = &dev->dvb->frontend[0];
		si2168_config.i2c_adapter = &adapter;
		si2168_config.ts_clock_inv = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2168", NULL, demod_i2c,
						dev->board.demod_addr,
						&si2168_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;

		/* attach tuner chip */
		si2157_config.fe = dev->dvb->frontend[0];
#ifdef CONFIG_MEDIA_CONTROLLER_DVB
		si2157_config.mdev = dev->media_dev;
#endif
		si2157_config.if_port = 1;
		si2157_config.inversion = false;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2157", NULL, tuner_i2c,
						dev->board.tuner_addr,
						&si2157_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dev->cx231xx_reset_analog_tuner = NULL;
		dev->dvb->i2c_client_tuner = client;
		break;
	}
	case CX231XX_BOARD_ASTROMETA_T2HYBRID:
	{
		struct mn88473_config mn88473_config = {};

		/* attach demodulator chip */
		mn88473_config.i2c_wr_max = 16;
		mn88473_config.xtal = 25000000;
		mn88473_config.fe = &dev->dvb->frontend[0];

		/* perform probe/init/attach */
		client = dvb_module_probe("mn88473", NULL, demod_i2c,
						dev->board.demod_addr,
						&mn88473_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		/* attach tuner chip */
		dvb_attach(r820t_attach, dev->dvb->frontend[0],
			   tuner_i2c,
			   &astrometa_t2hybrid_r820t_config);
		break;
	}
	case CX231XX_BOARD_HAUPPAUGE_935C:
	{
		struct si2157_config si2157_config = {};
		struct si2168_config si2168_config = {};

		/* attach demodulator chip */
		si2168_config.ts_mode = SI2168_TS_SERIAL;
		si2168_config.fe = &dev->dvb->frontend[0];
		si2168_config.i2c_adapter = &adapter;
		si2168_config.ts_clock_inv = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2168", NULL, demod_i2c,
						dev->board.demod_addr,
						&si2168_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;
		dev->dvb->frontend[0]->ops.i2c_gate_ctrl = NULL;

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;

		/* attach tuner */
		si2157_config.fe = dev->dvb->frontend[0];
#ifdef CONFIG_MEDIA_CONTROLLER_DVB
		si2157_config.mdev = dev->media_dev;
#endif
		si2157_config.if_port = 1;
		si2157_config.inversion = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2157", NULL, tuner_i2c,
						dev->board.tuner_addr,
						&si2157_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dev->cx231xx_reset_analog_tuner = NULL;
		dev->dvb->i2c_client_tuner = client;
		break;
	}
	case CX231XX_BOARD_HAUPPAUGE_975:
	{
		struct i2c_adapter *adapter2;
		struct si2157_config si2157_config = {};
		struct lgdt3306a_config lgdt3306a_config = {};
		struct si2168_config si2168_config = {};

		/* attach first demodulator chip */
		lgdt3306a_config = hauppauge_955q_lgdt3306a_config;
		lgdt3306a_config.fe = &dev->dvb->frontend[0];
		lgdt3306a_config.i2c_adapter = &adapter;

		/* perform probe/init/attach */
		client = dvb_module_probe("lgdt3306a", NULL, demod_i2c,
						dev->board.demod_addr,
						&lgdt3306a_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[0] = client;

		/* attach second demodulator chip */
		si2168_config.ts_mode = SI2168_TS_SERIAL;
		si2168_config.fe = &dev->dvb->frontend[1];
		si2168_config.i2c_adapter = &adapter2;
		si2168_config.ts_clock_inv = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2168", NULL, adapter,
						dev->board.demod_addr2,
						&si2168_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dvb->i2c_client_demod[1] = client;
		dvb->frontend[1]->id = 1;

		/* define general-purpose callback pointer */
		dvb->frontend[0]->callback = cx231xx_tuner_callback;
		dvb->frontend[1]->callback = cx231xx_tuner_callback;

		/* attach tuner */
		si2157_config.fe = dev->dvb->frontend[0];
#ifdef CONFIG_MEDIA_CONTROLLER_DVB
		si2157_config.mdev = dev->media_dev;
#endif
		si2157_config.if_port = 1;
		si2157_config.inversion = true;

		/* perform probe/init/attach */
		client = dvb_module_probe("si2157", NULL, adapter,
						dev->board.tuner_addr,
						&si2157_config);
		if (!client) {
			result = -ENODEV;
			goto out_free;
		}
		dev->cx231xx_reset_analog_tuner = NULL;
		dvb->i2c_client_tuner = client;

		dvb->frontend[1]->tuner_priv = dvb->frontend[0]->tuner_priv;

		memcpy(&dvb->frontend[1]->ops.tuner_ops,
			&dvb->frontend[0]->ops.tuner_ops,
			sizeof(struct dvb_tuner_ops));
		break;
	}
	case CX231XX_BOARD_AVERMEDIA_H830:
		/* Already attached by h830_demod_bringup(). */
		if (!dev->dvb->frontend[0]) {
			result = -ENODEV;
			goto out_free;
		}

		/*
		 * The tuner has its own I2C master, so there is no gate to
		 * open.
		 */
		dev->dvb->frontend[0]->ops.i2c_gate_ctrl = NULL;
		dev->dvb->frontend[0]->callback = cx231xx_tuner_callback;

		if (!dvb_attach(tda18271_attach, dev->dvb->frontend[0],
				dev->board.tuner_addr, tuner_i2c,
				&h830_tunerconfig)) {
			dev_err(dev->dev, "H830: failed to attach TDA18271\n");
			result = -EINVAL;
			goto out_free;
		}
		h830_guard_tuner(dev, dev->dvb->frontend[0]);
		dev_info(dev->dev, "H830: TDA18271 attached on i2c bus %d\n",
			 i2c_adapter_id(tuner_i2c));
		break;
	default:
		dev_err(dev->dev,
			"%s/2: The frontend of your DVB/ATSC card isn't supported yet\n",
			dev->name);
		break;
	}
	if (!dvb->frontend[0]) {
		dev_err(dev->dev,
		       "%s/2: frontend initialization failed\n", dev->name);
		result = -EINVAL;
		goto out_free;
	}

	/* The first open can claim the H830 bus inside register_dvb(). */
	if (dev->model == CX231XX_BOARD_AVERMEDIA_H830)
		cx231xx_set_mode(dev, CX231XX_SUSPEND);

	/* register everything */
	result = register_dvb(dvb, THIS_MODULE, dev, dev->dev);

	if (result < 0)
		goto out_free;


	if (dev->h830_demod_client)
		h830_dbg_init(dev);
	dev_info(dev->dev, "Successfully loaded cx231xx-dvb\n");

	if (dev->model != CX231XX_BOARD_AVERMEDIA_H830)
		cx231xx_set_mode(dev, CX231XX_SUSPEND);
	mutex_unlock(&dev->lock);
	return result;

out_free:
	dev->cx231xx_reset_analog_tuner = NULL;
	dev->cx231xx_set_analog_freq = NULL;
	h830_demod_teardown(dev);
	/* remove I2C tuner */
	dvb_module_release(dvb->i2c_client_tuner);
	dvb->i2c_client_tuner = NULL;
	/* remove I2C demod(s) */
	dvb_module_release(dvb->i2c_client_demod[1]);
	dvb->i2c_client_demod[1] = NULL;
	dvb_module_release(dvb->i2c_client_demod[0]);
	dvb->i2c_client_demod[0] = NULL;
	dev->dvb = NULL;
	cx231xx_set_mode(dev, CX231XX_SUSPEND);
out_put:
	mutex_unlock(&dev->lock);
	cx231xx_dvb_put(dvb);
	return result;
}

static int dvb_fini(struct cx231xx *dev)
{
	if (!dev->board.has_dvb) {
		/* This device does not support the extension */
		return 0;
	}

	/* Stop analog ioctls entering this module before detaching the tuner. */
	mutex_lock(&dev->lock);
	dev->cx231xx_reset_analog_tuner = NULL;
	dev->cx231xx_set_analog_freq = NULL;
	mutex_unlock(&dev->lock);

	if (dev->dvb) {
		h830_dbg_exit(dev);
		unregister_dvb(dev->dvb);
		h830_demod_teardown(dev);
		cx231xx_dvb_put(dev->dvb);
		dev->dvb = NULL;
	}

	return 0;
}

static struct cx231xx_ops dvb_ops = {
	.id = CX231XX_DVB,
	.name = "Cx231xx dvb Extension",
	.init = dvb_init,
	.fini = dvb_fini,
};

static int __init cx231xx_dvb_register(void)
{
	/*
	 * A directory left by an earlier load makes debugfs_create_dir() fail.
	 */
	debugfs_lookup_and_remove("h830", NULL);
	h830_dbg_root = debugfs_create_dir("h830", NULL);

	return cx231xx_register_extension(&dvb_ops);
}

static void __exit cx231xx_dvb_unregister(void)
{
	cx231xx_unregister_extension(&dvb_ops);
	debugfs_remove_recursive(h830_dbg_root);
	h830_dbg_root = NULL;
}

module_init(cx231xx_dvb_register);
module_exit(cx231xx_dvb_unregister);
