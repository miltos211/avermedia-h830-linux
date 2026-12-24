/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * struct cx231xx_dvb was in cx231xx-dvb.c:
 * Copyright (C) 2008 <srinivasa.deevi at conexant dot com>
 * Moved and changed 2026 for the AVerMedia H830
 */
#ifndef CX231XX_DVB_H
#define CX231XX_DVB_H

#include <media/dmxdev.h>
#include <media/dvb_demux.h>
#include <media/dvb_net.h>
#include <media/dvb_frontend.h>

#define CX231XX_DVB_MAX_FRONTENDS 2

struct cx231xx_dvb {
	struct dvb_frontend *frontend[CX231XX_DVB_MAX_FRONTENDS];

	/* An H830 frontend fd can outlive the demodulator I2C client. */
	struct dvb_frontend h830_fe;
	struct module *h830_demod_owner;
	struct kref ref;

	/* feed count management */
	struct mutex lock;
	int nfeeds;
	bool stopping;		/* quiesced before waiting for file close */
	unsigned int bus_users;	/* frontend and demux lifetimes */

	/* general boilerplate stuff */
	struct dvb_adapter adapter;
	struct dvb_demux demux;
	struct dmxdev dmxdev;
	struct dmx_frontend fe_hw;
	struct dmx_frontend fe_mem;
	struct dvb_net net;
	struct i2c_client *i2c_client_demod[2];
	struct i2c_client *i2c_client_tuner;
};

/*
 * DMX_STOP can hold dmxdev->mutex while it waits for a sleeping reader, so wake
 * the readers first. dmxdev->lock keeps a slot from being reused meanwhile:
 * filter_state_set() takes it before freeing one (Linux 6.12).
 */
static inline void cx231xx_wake_filters(struct dmxdev *dmxdev, int error)
{
	int i;

	for (i = 0; i < dmxdev->filternum; i++) {
		struct dmxdev_filter *filter = &dmxdev->filter[i];

		spin_lock_irq(&dmxdev->lock);
		if (filter->state != DMXDEV_STATE_FREE) {
			filter->buffer.error = error;
			wake_up_all(&filter->buffer.queue);
		}
		spin_unlock_irq(&dmxdev->lock);
	}
}

static inline void cx231xx_signal_readers(struct dmxdev *dmxdev, int error)
{
	spin_lock_irq(&dmxdev->lock);
	dmxdev->dvr_buffer.error = error;
	spin_unlock_irq(&dmxdev->lock);
	wake_up_all(&dmxdev->dvr_buffer.queue);

	cx231xx_wake_filters(dmxdev, error);
}

void cx231xx_dvb_put(struct cx231xx_dvb *dvb);
void cx231xx_hold_frontend(struct cx231xx_dvb *dvb);

#endif
