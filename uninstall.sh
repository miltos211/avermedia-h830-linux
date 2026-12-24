#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Remove the AVerMedia H830 driver and bring back the kernel's own modules.

set -euo pipefail

# On Debian dkms is in /usr/sbin, which is not in a normal user's PATH.
PATH+=:/usr/sbin:/sbin

FIRMWARE=dvb-demod-af9033-h830.fw
tree=/var/lib/dkms/h830

die() {
    echo "Error: $*" >&2
    exit 1
}

(($# == 0)) || die 'uninstall.sh takes no options'
[[ -d $tree ]] || die 'the driver is not installed'
command -v dkms >/dev/null || die 'dkms is missing, please install it'
sudo=
if ((EUID)); then
    command -v sudo >/dev/null || die 'uninstalling needs sudo. Or run this as root'
    sudo=sudo
fi

kernels=()
for link in "$tree"/kernel-*; do
    [[ -L $link ]] || continue
    link=${link##*/kernel-}
    kernels+=("${link%-*}")
done

for link in "$tree"/*/source; do
    [[ -L $link ]] || continue
    version=$(basename "${link%/source}")
    $sudo dkms remove "h830/$version" --all
    $sudo rm -rf "/usr/src/h830-$version"
done

missing=
for kernel in "${kernels[@]}"; do
    for name in af9033 cx231xx cx231xx-dvb cx231xx-alsa; do
        path=$(modinfo -k "$kernel" -n "$name" 2>/dev/null || true)
        [[ $path == */kernel/drivers/* ]] && continue
        echo "The kernel's own $name is not back for $kernel" >&2
        missing=1
    done
done
[[ ! $missing ]] || die 'please reinstall the kernel package (Debian: apt install --reinstall linux-image-...)'

echo
echo "The driver is removed and the kernel's own modules are back."
[[ ! -e /sys/module/cx231xx ]] || echo 'The H830 driver stays loaded until you reboot.'
if compgen -G "/lib/firmware/$FIRMWARE*" >/dev/null; then
    echo "The TV firmware is still there: /lib/firmware/$FIRMWARE"
fi
