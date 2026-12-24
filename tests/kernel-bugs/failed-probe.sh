#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# THIS CAN CRASH THE KERNEL if the bug is there. You may have to reboot.
#
# cx231xx: a failed probe cleans up while the video device is still open.
#
# udev opens every new video device for a moment. If probe fails just then, the
# media device is freed before the last close, which still uses it. Mostly you
# get the warning "ida_free called for id=1 which is not allocated", sometimes
# a real crash. It depends on luck, so this tries up to 30 times.
#
# It needs a cx231xx device that the loaded driver does not know, like the H830
# with the driver of the kernel.
#
# usage: failed-probe.sh --yes-crash-it VENDOR PRODUCT    (as root, like 07ca 0830)

[ "$1" = --yes-crash-it ] && [ $# = 3 ] || { sed -n '4,17s/^# \{0,1\}//p' "$0"; exit 2; }
shift
[ "$(id -u)" = 0 ] || { echo "Run it as root"; exit 2; }
driver=/sys/bus/usb/drivers/cx231xx
modprobe cx231xx || exit 2
if ls $driver | grep -q :; then
	echo "The driver already runs a device, so this would test nothing"
	exit 2
fi

sync
mark="failed-probe test $$"
echo "$mark" > /dev/kmsg
log() { dmesg | sed "1,/$mark/d"; }
fails() { log | grep -c 'probe with driver cx231xx failed'; }

echo "$1 $2" > $driver/new_id || exit 2
sleep 1
interface=$(log | sed -n 's/.*cx231xx \([0-9.:-]*\): probe with driver.*/\1/p' | tail -1)
tries=1
while [ -n "$interface" ] && [ $tries -lt 30 ] && ! log | grep -q 'ida_free called for'; do
	# fails, like the first time
	echo "$interface" > $driver/bind
	sleep .5
	tries=$((tries + 1))
done 2>/dev/null
echo "$1 $2" > $driver/remove_id

if log | grep -qE 'BUG:|kernel BUG|Oops|general protection fault'; then
	echo "BUG: the kernel crashed, see dmesg. Please reboot"
	exit 1
fi
if log | grep -q 'ida_free called for'; then
	echo "BUG: warning after $(fails) failed probes"
	exit 1
fi
[ "$(fails)" -gt 0 ] || { echo "Probe did not fail, so this tested nothing"; exit 2; }
echo "OK: no warning in $(fails) failed probes"
