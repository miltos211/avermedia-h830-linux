#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# THIS CRASHES THE KERNEL if the bug is there. You will have to reboot.
#
# cx231xx: unplugging while a video device is open leaves it in use after free.
#
# The driver says it will clean up when the program closes the device, but
# nothing does. Its memory is freed anyway, and stays in the driver's list.
# With CONFIG_DEBUG_LIST one of the next probes ends in "kernel BUG at
# lib/list_debug.c". For me it was the first or the second.
# It unbinds the driver, you don't have to pull the stick.
#
# usage: unplug-while-open.sh --yes-crash-it    (as root)

[ "$1" = --yes-crash-it ] || { sed -n '4,15s/^# \{0,1\}//p' "$0"; exit 2; }
[ "$(id -u)" = 0 ] || { echo "Run it as root"; exit 2; }
driver=/sys/bus/usb/drivers/cx231xx
interface=$(ls $driver 2>/dev/null | grep -m1 :)
[ -n "$interface" ] || { echo "No device uses cx231xx"; exit 2; }

nodes() { ls "$driver/$interface/video4linux" 2>/dev/null | grep '^video' | sort -V; }

before=$(nodes | wc -l)
sync
for i in 1 2; do
	node=/dev/$(nodes | tail -1)
	echo "round $i: unbind while $node is open"
	exec 3<>"$node" || exit 2
	echo "$interface" > $driver/unbind
	exec 3<&-
	echo "$interface" > $driver/bind || exit 1
	# udev needs a moment to make the new device
	sleep 3
done
after=$(nodes | wc -l)
if [ "$after" -gt "$before" ]; then
	echo "BUG: $before video devices before, $after now"
	exit 1
fi
echo "OK: still alive, nothing left behind"
