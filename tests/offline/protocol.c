// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Runs the driver's own checks for replies and firmware on made-up data.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
#include "../../driver/h830-protocol.h"

/* Copies of the exact size, so that reading too far gets caught. */
static int reply(const u8 *data, size_t len, u8 seq)
{
	u8 *p = malloc(len ? len : 1);
	int ret;

	memcpy(p, data, len);
	ret = ite_validate_reply(p, len, seq);
	free(p);
	return ret;
}

static bool firmware(const u8 *data, size_t len)
{
	u8 *p = malloc(len ? len : 1);
	bool ret;

	memcpy(p, data, len);
	ret = ite_valid_firmware(p, len);
	free(p);
	return ret;
}

int main(void)
{
	/* length, sequence, status, data, checksum */
	const u8 good[] = { 5, 0xff, 0, 0x42, 0xbe, 0xff };
	const u8 failed[] = { 5, 0xff, 1, 0x42, 0xbe, 0xfe };
	const u8 empty[] = { 4, 0xff, 0, 0, 0xff };
	const u8 tiny[] = { 1, 0xff };
	const u8 leftovers[] = { 0x6f, 3, 0, 0, 0xff, 0xff };
	/* three blocks: 3 bytes of data, 300 bytes, none */
	const u8 fw[324] = {
		1, 0x41, 0, 0, 3, 0xfb, 0xbe, 1, 2, 3,
		1, 0x41, 0x23, 1, 0x2c, 0xaf, 0xbd,
		[317] = 2, 1, 2, 0, 0, 0xfb, 0xfe,
	};
	/* right checksum, but there is no core 3 */
	const u8 core3[] = { 3, 0x41, 0, 0, 1, 0xfb, 0xbe, 9 };
	u8 bad[sizeof(fw)];
	size_t i;

	assert(reply(good, sizeof(good), 0xff) == 0);
	assert(reply(empty, sizeof(empty), 0xff) == 0);
	assert(reply(tiny, sizeof(tiny), 0xff) == -EMSGSIZE);
	assert(reply(good, sizeof(good), 0) == -EPROTO);
	assert(reply(failed, sizeof(failed), 0xff) == -EIO);
	assert(reply(leftovers, sizeof(leftovers), 0xff) == -EMSGSIZE);
	for (i = 0; i < sizeof(good); i++)
		assert(reply(good, i, 0xff) == -EMSGSIZE);
	for (i = 1; i < sizeof(good); i++) {
		memcpy(bad, good, sizeof(good));
		bad[i] ^= 0x10;
		assert(reply(bad, sizeof(good), 0xff) == -EBADMSG);
	}

	assert(firmware(fw, sizeof(fw)));
	assert(!firmware(core3, sizeof(core3)));
	/* cut off anywhere is wrong, except right between two blocks */
	for (i = 0; i < sizeof(fw); i++)
		assert(firmware(fw, i) == (i == 10 || i == 317));
	for (i = 0; i < 7; i++) {
		memcpy(bad, fw, sizeof(fw));
		bad[i] ^= 0x10;
		assert(!firmware(bad, sizeof(fw)));
	}

	puts("protocol: OK");
	return 0;
}
