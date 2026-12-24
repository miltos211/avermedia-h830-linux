#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# THIS CRASHES THE KERNEL if the bug is there. You will have to reboot.
#
# cx231xx: closing the radio device follows a NULL pointer.
#
# cx231xx_close() always calls _vb2_fop_release(), but the radio device has no
# buffer queue. No board in the kernel has a radio, so nobody could hit it. Add
# one and udev does, by opening and closing the new device.
#
# usage: radio-close.sh --yes-crash-it [/dev/radioN]

[ "$1" = --yes-crash-it ] || { sed -n '4,13s/^# \{0,1\}//p' "$0"; exit 2; }
node=${2:-/dev/radio0}
[ -c "$node" ] || { echo "No $node. The driver in the kernel has no board with a radio."; exit 2; }
driver=$(readlink "/sys/class/video4linux/${node##*/}/device/driver")
[ "${driver##*/}" = cx231xx ] || { echo "$node is not a cx231xx radio"; exit 2; }
sync
echo "Closing $node. If nothing follows, udev was first and it already crashed: see dmesg"
exec 3<>"$node" || exit 2
exec 3<&-
echo "OK: still alive after closing $node"
