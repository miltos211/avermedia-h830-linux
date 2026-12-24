// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ITE command protocol over I2C.
 *
 * On the AVerMedia H830 the AF9033 sits directly on an I2C master of the
 * CX23102, with no AF9035 bridge in between. It still wants the frames that
 * af9035.c sends over USB:
 *
 *	request:  len | mbox | cmd | seq | payload... | checksum(2)
 *	reply:    len | seq  | status   | data...     | checksum(2)
 *
 * len is the frame size minus one. The checksum is the inverted sum of all
 * bytes from index 1, with odd indices as the high byte. The top byte of a
 * register address goes in mbox, the low two in the payload.
 *
 * The frames and the firmware download follow af9035.c:
 * Copyright (C) 2009 Antti Palosaari <crope@iki.fi>
 * Copyright (C) 2012 Antti Palosaari <crope@iki.fi>
 */

#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>

#include "h830-ite.h"

#include "h830-protocol.h"

#define CMD_MEM_RD	0x00
#define CMD_MEM_WR	0x01
#define CMD_FW_DL	0x21
#define CMD_FW_BOOT	0x23
#define CMD_FW_DL_BEGIN	0x24
#define CMD_FW_DL_END	0x25

/*
 * Until a reply is ready the chip hands out leftovers, usually
 * 6f 03 00 00 ff ff. The bridge reads at most 80 bytes at a time and no reply
 * here comes close, so a longer length means "ask again".
 */
#define ITE_MAX_REPLY	80
#define ITE_REPLY_MS	200

/* Payload bytes per FW_DL frame, as the Windows driver uses */
#define ITE_FW_CHUNK	249

struct h830_ite {
	struct i2c_adapter *parent;
	struct i2c_adapter adap;	/* virtual bus af9033 binds to */
	struct device *dev;
	u8 addr;
	u8 seq;
	struct mutex lock;
	u8 buf[ITE_BUF_LEN];
};

/* Pass as rlen to send a command the chip does not acknowledge. */
#define ITE_NO_ACK	(-1)

/*
 * Write and read are separate transfers: cx231xx would turn a combined one into
 * a sub-addressed read and eat the first bytes of the frame.
 *
 * The chip NAKs reads during the firmware download, so FW_DL gets no ack.
 */
static int ite_ctrl_msg(struct h830_ite *ite, u8 cmd, u8 mbox,
			const u8 *wbuf, int wlen, u8 *rbuf, int rlen)
{
	struct i2c_msg msg;
	unsigned long end;
	u8 *buf = ite->buf;
	u8 seq;
	u16 checksum;
	int len, ret, tries = 0;

	if (wlen < 0 || wlen > ITE_MAX_WLEN ||
	    rlen < ITE_NO_ACK || rlen > ITE_MAX_RLEN)
		return -EINVAL;

	mutex_lock(&ite->lock);

	len = ITE_HDR_LEN + wlen + ITE_CKSUM_LEN - 1;
	buf[0] = len;
	buf[1] = mbox;
	buf[2] = cmd;
	seq = ite->seq++;
	buf[3] = seq;
	if (wlen)
		memcpy(&buf[ITE_HDR_LEN], wbuf, wlen);
	checksum = ite_checksum(buf, len - 1);
	buf[len - 1] = checksum >> 8;
	buf[len] = checksum & 0xff;

	msg.addr = ite->addr;
	msg.flags = 0;
	msg.len = len + 1;
	msg.buf = buf;
	ret = i2c_transfer(ite->parent, &msg, 1);
	if (ret != 1) {
		ret = ret < 0 ? ret : -EIO;
		dev_dbg(ite->dev, "cmd %#04x write failed: %d\n", cmd, ret);
		goto out;
	}

	if (rlen == ITE_NO_ACK) {
		ret = 0;
		goto out;
	}

	/*
	 * Nearly always enough, the loop below does the rest. A write to
	 * 0x800000 restarts the core: 1 ms was never enough then, 2 ms not
	 * always.
	 */
	if (cmd == CMD_MEM_WR && mbox == 0x80 && !wbuf[4] && !wbuf[5])
		usleep_range(10000, 12000);
	else if (cmd == CMD_MEM_RD || cmd == CMD_MEM_WR)
		usleep_range(1000, 1200);
	else
		usleep_range(2000, 4000);

	len = ITE_ACK_HDR_LEN + rlen + ITE_CKSUM_LEN;
	end = jiffies + msecs_to_jiffies(ITE_REPLY_MS);
	for (;;) {
		bool last = time_after(jiffies, end);

		msg.addr = ite->addr;
		msg.flags = I2C_M_RD;
		msg.len = len;
		msg.buf = buf;
		ret = i2c_transfer(ite->parent, &msg, 1);
		if (ret == 1 && buf[0] < ITE_MAX_REPLY)
			break;
		if (ret != 1 && ret != -EPIPE) {
			ret = ret < 0 ? ret : -EIO;
			dev_dbg(ite->dev, "cmd %#04x read failed: %d\n",
				cmd, ret);
			goto out;
		}
		if (last) {
			dev_err_ratelimited(ite->dev,
					    "TV chip does not answer cmd %#04x: %*ph\n",
					    cmd, ret == 1 ? len : 0, buf);
			ret = -ETIMEDOUT;
			goto out;
		}
		tries++;
		usleep_range(2000, 3000);
	}
	if (tries)
		dev_dbg(ite->dev, "cmd %#04x mbox %#04x: reply after %d more reads\n",
			cmd, mbox, tries);

	if (buf[0] + 1 != len) {
		int extra = buf[0] + 1 - len;

		dev_dbg(ite->dev,
			"cmd %#04x bad reply length %u, wanted %d: %*ph\n",
			cmd, buf[0], len, len, buf);

		/*
		 * A short read leaves the rest behind, and every later exchange
		 * is then one reply off. So drain it.
		 */
		if (extra > 0 && extra <= ITE_BUF_LEN) {
			msg.addr = ite->addr;
			msg.flags = I2C_M_RD;
			msg.len = extra;
			msg.buf = buf;
			if (i2c_transfer(ite->parent, &msg, 1) == 1)
				dev_dbg(ite->dev, "drained %d stale bytes\n",
					extra);
		}
		ret = -EIO;
		goto out;
	}

	ret = ite_validate_reply(buf, len, seq);
	if (ret) {
		dev_dbg(ite->dev, "cmd %#04x seq %u invalid reply (%d)\n",
			cmd, seq, ret);
		goto out;
	}

	if (rlen)
		memcpy(rbuf, &buf[ITE_ACK_HDR_LEN], rlen);
	ret = 0;
out:
	mutex_unlock(&ite->lock);
	return ret;
}

int h830_ite_rd_regs(struct h830_ite *ite, u32 reg, u8 *val, int len)
{
	u8 wbuf[] = { len, 2, 0, 0, (reg >> 8) & 0xff, reg & 0xff };
	int ret;

	if (!val || len <= 0 || len > ITE_MAX_RLEN)
		return -EINVAL;

	ret = ite_ctrl_msg(ite, CMD_MEM_RD, (reg >> 16) & 0xff,
			   wbuf, sizeof(wbuf), val, len);
	/* A bad reply can be discarded. Never replay a command write. */
	if (ret == -EPROTO || ret == -EBADMSG || ret == -EIO)
		ret = ite_ctrl_msg(ite, CMD_MEM_RD, (reg >> 16) & 0xff,
				   wbuf, sizeof(wbuf), val, len);
	if (ret)
		dev_dbg(ite->dev, "rd reg %#08x len %d failed: %d\n",
			reg, len, ret);

	return ret;
}
EXPORT_SYMBOL_GPL(h830_ite_rd_regs);

int h830_ite_wr_regs(struct h830_ite *ite, u32 reg, const u8 *val, int len)
{
	u8 wbuf[6 + 64];
	int ret;

	if (!val || len <= 0 || len > (int)sizeof(wbuf) - 6)
		return -EINVAL;

	wbuf[0] = len;
	wbuf[1] = 2;
	wbuf[2] = 0;
	wbuf[3] = 0;
	wbuf[4] = (reg >> 8) & 0xff;
	wbuf[5] = (reg >> 0) & 0xff;
	memcpy(&wbuf[6], val, len);

	ret = ite_ctrl_msg(ite, CMD_MEM_WR, (reg >> 16) & 0xff,
			   wbuf, 6 + len, NULL, 0);
	if (ret)
		dev_dbg(ite->dev, "wr reg %#08x len %d failed: %d\n",
			reg, len, ret);

	return ret;
}
EXPORT_SYMBOL_GPL(h830_ite_wr_regs);

/*
 * AF9035 firmware format: blocks, each with a 7-byte header { core, address
 * (BE), length (BE), ~checksum (BE) }. The header is sent along as part of the
 * block.
 */
int h830_ite_download_fw(struct h830_ite *ite, const u8 *fw, size_t fw_len)
{
	size_t off = 0;
	int ret, blocks = 0;

	if (!ite_valid_firmware(fw, fw_len))
		return -EINVAL;

	while (off < fw_len) {
		size_t block_len = 7 + (fw[off + 3] << 8 | fw[off + 4]);
		size_t sent = 0;

		ret = ite_ctrl_msg(ite, CMD_FW_DL_BEGIN, 0, NULL, 0, NULL, 0);
		if (ret)
			goto err;

		while (sent < block_len) {
			size_t n = min_t(size_t, block_len - sent,
					 ITE_FW_CHUNK);

			ret = ite_ctrl_msg(ite, CMD_FW_DL, 0,
					   &fw[off + sent], n, NULL,
					   ITE_NO_ACK);
			if (ret)
				goto err;
			sent += n;
		}

		ret = ite_ctrl_msg(ite, CMD_FW_DL_END, 0, NULL, 0, NULL, 0);
		if (ret)
			goto err;

		off += block_len;
		blocks++;
	}

	ret = ite_ctrl_msg(ite, CMD_FW_BOOT, 0, NULL, 0, NULL, 0);
	if (ret) {
		dev_err(ite->dev, "firmware boot failed: %d\n", ret);
		return ret;
	}

	dev_info(ite->dev, "downloaded %d firmware blocks, %zu bytes, booted\n",
		 blocks, off);
	return 0;

err:
	dev_err(ite->dev, "firmware download failed in block %d: %d\n",
		blocks, ret);
	return ret;
}
EXPORT_SYMBOL_GPL(h830_ite_download_fw);

/*
 * The bus af9033 binds to. Its regmap makes only two kinds of transfer, a
 * register read and a register write. Refuse anything else instead of guessing.
 */
static int h830_ite_xfer(struct i2c_adapter *adap, struct i2c_msg msg[],
			 int num)
{
	struct h830_ite *ite = i2c_get_adapdata(adap);
	u32 reg;
	int ret;

	if (num < 1 || num > 2)
		return -EOPNOTSUPP;
	if (msg[0].addr != ite->addr || (num == 2 && msg[1].addr != ite->addr))
		return -ENXIO;

	if (num == 2 && msg[0].len == 3 &&
	    !(msg[0].flags & I2C_M_RD) && (msg[1].flags & I2C_M_RD)) {
		reg = msg[0].buf[0] << 16 | msg[0].buf[1] << 8 | msg[0].buf[2];
		ret = h830_ite_rd_regs(ite, reg, msg[1].buf, msg[1].len);
	} else if (num == 1 && msg[0].len > 3 && !(msg[0].flags & I2C_M_RD)) {
		reg = msg[0].buf[0] << 16 | msg[0].buf[1] << 8 | msg[0].buf[2];
		ret = h830_ite_wr_regs(ite, reg, &msg[0].buf[3],
				       msg[0].len - 3);
	} else {
		dev_dbg(ite->dev, "unsupported transfer: num=%d len=%u%s\n",
			num, msg[0].len,
			(msg[0].flags & I2C_M_RD) ? " read" : "");
		return -EOPNOTSUPP;
	}

	return ret ? ret : num;
}

static u32 h830_ite_func(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C;
}

static const struct i2c_algorithm h830_ite_algo = {
	.master_xfer   = h830_ite_xfer,
	.functionality = h830_ite_func,
};

struct i2c_adapter *h830_ite_get_adapter(struct h830_ite *ite)
{
	return &ite->adap;
}
EXPORT_SYMBOL_GPL(h830_ite_get_adapter);

struct h830_ite *h830_ite_create(struct i2c_adapter *parent, u8 addr,
				 struct device *dev)
{
	struct h830_ite *ite;

	ite = kzalloc(sizeof(*ite), GFP_KERNEL);
	if (!ite)
		return NULL;

	ite->parent = parent;
	ite->dev = dev;
	ite->addr = addr;
	mutex_init(&ite->lock);

	strscpy(ite->adap.name, "h830 ITE command bus", sizeof(ite->adap.name));
	ite->adap.algo = &h830_ite_algo;
	/*
	 * A transfer here holds this bus's lock while it locks the parent's.
	 * As a child of the parent adapter it gets its own lockdep subclass,
	 * otherwise lockdep reports a circular dependency and turns itself off.
	 */
	ite->adap.dev.parent = &parent->dev;
	i2c_set_adapdata(&ite->adap, ite);
	if (i2c_add_adapter(&ite->adap)) {
		mutex_destroy(&ite->lock);
		kfree(ite);
		return NULL;
	}

	return ite;
}
EXPORT_SYMBOL_GPL(h830_ite_create);

void h830_ite_destroy(struct h830_ite *ite)
{
	if (!ite)
		return;
	i2c_del_adapter(&ite->adap);
	mutex_destroy(&ite->lock);
	kfree(ite);
}
EXPORT_SYMBOL_GPL(h830_ite_destroy);

MODULE_DESCRIPTION("ITE command protocol over I2C for AF9033 without an AF9035 bridge");
MODULE_LICENSE("GPL");
