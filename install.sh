#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Install the AVerMedia H830 driver through DKMS.
#
# It replaces the kernel's cx231xx and af9033 modules, which other TV sticks
# use too. uninstall.sh brings them back.

set -euo pipefail

# On Debian dkms is in /usr/sbin, which is not in a normal user's PATH.
PATH+=:/usr/sbin:/sbin

FIRMWARE=dvb-demod-af9033-h830.fw
here=$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")
kernelver=$(uname -r)
kernel_source_dir=/lib/modules/$kernelver/build
. "$here/dkms.conf"
module=$PACKAGE_NAME/$PACKAGE_VERSION
src=/usr/src/$PACKAGE_NAME-$PACKAGE_VERSION

die() {
    echo "Error: $*" >&2
    exit 1
}

# Other devices that use a module that gets replaced.
others() {
    local dev
    for dev in /sys/bus/usb/drivers/cx231xx/*:* /sys/bus/i2c/drivers/af9033/*-*; do
        [[ -e $dev ]] || continue
        dev=$(readlink -f "$dev")
        while [[ $dev == /sys/* && ! -e $dev/idVendor ]]; do dev=${dev%/*}; done
        [[ -e $dev/idVendor ]] || continue
        echo "$(<"$dev/idVendor"):$(<"$dev/idProduct") $(cat "$dev/product" 2>/dev/null || true)"
    done | sort -u | grep -v '^07ca:0830' || true
}

(($# == 0)) || die 'install.sh takes no options'
[[ $kernelver =~ $BUILD_EXCLUSIVE_KERNEL ]] || die "this driver needs a 6.12 kernel, you have $kernelver"
command -v dkms >/dev/null || die 'dkms is missing, please install it'
[[ -e $kernel_source_dir/Makefile ]] ||
    die "the headers for your kernel $kernelver are missing. Update your system and reboot, then
install them (Debian: linux-headers-amd64) and try again"
sudo=
if ((EUID)); then
    command -v sudo >/dev/null || die 'installing needs sudo. Or run this as root'
    sudo=sudo
fi

found=$(others)
if [[ $found ]]; then
    echo 'These devices will use the new driver too, and it was never tested with them:'
    echo "$found"
    read -rp 'Continue? [y/N] ' answer || die 'no answer'
    [[ $answer == [yY] || $answer == [yY][eE][sS] ]] || die 'cancelled, nothing was changed'
fi

if ! compgen -G "/lib/firmware/$FIRMWARE*" >/dev/null; then
    "$here/firmware/get-firmware.sh" ||
        echo 'TV and radio need this firmware. You can run firmware/get-firmware.sh later.' >&2
    echo
fi

loaded=
[[ ! -e /sys/module/cx231xx && ! -e /sys/module/af9033 ]] || loaded=1

if [[ -e /var/lib/dkms/$module ]]; then
    $sudo dkms remove "$module" --all
fi
$sudo rm -rf "$src"
$sudo mkdir -p "$src/driver/include"
$sudo cp "$here"/{Makefile,dkms.conf,LICENSE} "$src/"
$sudo cp "$here"/driver/{Kbuild,*.c,*.h} "$src/driver/"
$sudo cp "$here"/driver/include/*.h "$src/driver/include/"
$sudo dkms install "$module" -k "$kernelver"

# A newer kernel may be installed already and only wait for a reboot.
for dir in /lib/modules/*/; do
    other=$(basename "$dir")
    [[ $other != "$kernelver" && $other =~ $BUILD_EXCLUSIVE_KERNEL && -e $dir/modules.dep ]] || continue
    if [[ -e $dir/build/Makefile ]]; then
        $sudo dkms install "$module" -k "$other" ||
            echo "Building for kernel $other failed. The stick will not work with that one." >&2
    elif [[ $(printf '%s\n' "$kernelver" "$other" | sort -V | tail -1) == "$other" ]]; then
        echo "Kernel $other is installed without its headers. The stick will not work with that one." >&2
    fi
done

echo
echo 'The driver is installed.'
if [[ $loaded ]]; then
    echo 'An older one is still loaded, please reboot.'
else
    echo 'If the stick is plugged in, unplug it and plug it back in.'
fi
if [[ $(mokutil --sb-state 2>/dev/null) == *enabled* ]]; then
    echo
    echo 'Secure Boot is on. If the driver does not load, its key is not enrolled yet:'
    echo '  sudo mokutil --import /var/lib/dkms/mok.pub'
    echo 'Then reboot and confirm it.'
fi
