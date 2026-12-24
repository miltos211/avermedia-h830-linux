# SPDX-License-Identifier: GPL-2.0-or-later
# install.sh installs the modules, through DKMS.

KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/driver modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/driver clean

.PHONY: all clean
