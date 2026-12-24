#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# cx231xx: the option card=N does nothing.
#
# The driver has the option, but never reads it. In similar drivers, like
# em28xx, it is how you try a board that is not in the list yet.
# It unloads the driver and loads it again, so close TV and radio first.
#
# usage: card-option.sh    (as root)

[ $# = 0 ] || { sed -n '4,10s/^# \{0,1\}//p' "$0"; exit 2; }
[ "$(id -u)" = 0 ] || { echo "Run it as root"; exit 2; }

# Card 0 is "unknown board", the harmless choice if the option ever works.
want=0
mark="card-option test $$"

unload() { modprobe -r cx231xx_alsa cx231xx_dvb cx231xx; }

card() { dmesg | sed "1,/$mark/d" | sed -n 's/.*Identified as.*(card=\([0-9]*\)).*/\1/p' | tail -1; }

unload || exit 2
echo "$mark" > /dev/kmsg
modprobe cx231xx card=$want || exit 2
for i in $(seq 20); do
	[ -n "$(card)" ] && break
	sleep 1
done
got=$(card)
sleep 3
unload && modprobe cx231xx

[ -n "$got" ] || { echo "The driver found no device"; exit 2; }
echo "asked for card $want, the driver took card $got"
[ "$got" = "$want" ] || { echo "BUG: the option is ignored"; exit 1; }
echo "OK, or your device is card $want anyway"
