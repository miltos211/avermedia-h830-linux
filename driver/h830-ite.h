/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ITE command protocol for an AF9033 on a plain I2C bus, see h830-ite.c. */

#ifndef H830_ITE_H
#define H830_ITE_H

#include <linux/i2c.h>

struct h830_ite;

struct h830_ite *h830_ite_create(struct i2c_adapter *parent, u8 addr,
				 struct device *dev);
void h830_ite_destroy(struct h830_ite *ite);
struct i2c_adapter *h830_ite_get_adapter(struct h830_ite *ite);

int h830_ite_rd_regs(struct h830_ite *ite, u32 reg, u8 *val, int len);
int h830_ite_wr_regs(struct h830_ite *ite, u32 reg, const u8 *val, int len);
int h830_ite_download_fw(struct h830_ite *ite, const u8 *fw, size_t fw_len);

#endif /* H830_ITE_H */
