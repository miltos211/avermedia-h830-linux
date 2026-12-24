/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ITE command frames for the AVerMedia H830.
 *
 * ite_checksum() is af9035_checksum() from af9035.c:
 * Copyright (C) 2009 Antti Palosaari <crope@iki.fi>
 * Copyright (C) 2012 Antti Palosaari <crope@iki.fi>
 */
#ifndef H830_PROTOCOL_H
#define H830_PROTOCOL_H

#define ITE_HDR_LEN	4
#define ITE_ACK_HDR_LEN	3
#define ITE_CKSUM_LEN	2
/* The one-byte length excludes itself. */
#define ITE_BUF_LEN	256
#define ITE_MAX_WLEN	(ITE_BUF_LEN - ITE_HDR_LEN - ITE_CKSUM_LEN)
#define ITE_MAX_RLEN	(ITE_BUF_LEN - ITE_ACK_HDR_LEN - ITE_CKSUM_LEN)

static u16 ite_checksum(const u8 *buf, size_t len)
{
	size_t i;
	u16 checksum = 0;

	for (i = 1; i < len; i++) {
		if (i % 2)
			checksum += buf[i] << 8;
		else
			checksum += buf[i];
	}
	return ~checksum;
}

/* Compare sequence only after checking the whole frame. */
static inline int ite_validate_reply(const u8 *buf, size_t len, u8 seq)
{
	if (len < ITE_ACK_HDR_LEN + ITE_CKSUM_LEN || buf[0] + 1U != len)
		return -EMSGSIZE;
	if (ite_checksum(buf, len - 2) != ((buf[len - 2] << 8) | buf[len - 1]))
		return -EBADMSG;
	if (buf[1] != seq)
		return -EPROTO;
	return buf[2] ? -EIO : 0;
}

/* Each block carries a checksum over its five header bytes only. */
static inline bool ite_valid_firmware(const u8 *fw, size_t size)
{
	if (!fw || !size)
		return false;

	while (size) {
		size_t len;

		if (size < 7 || (fw[0] != 1 && fw[0] != 2))
			return false;
		if ((u16)~((fw[0] << 8) + fw[1] + (fw[2] << 8) +
			  fw[3] + (fw[4] << 8)) != ((fw[5] << 8) | fw[6]))
			return false;
		len = 7 + (fw[3] << 8) + fw[4];
		if (len > size)
			return false;
		size -= len;
		fw += len;
	}
	return true;
}

#endif
