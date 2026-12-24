#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Get the TV firmware for the AVerMedia H830 out of its Windows driver.
#
# The checksums below match the ones Microsoft gives for these files. They are
# behind the Download button in the catalog, in base64.

set -euo pipefail

NAME=dvb-demod-af9033-h830.fw
NAME_SUM=c47dfc77fc93883a4fa7043315988b28240dfef4bfa879a7c0bed9f1b8f8ae50
RADIO=v4l-cx231xx-avcore-01.fw
CATALOG='https://www.catalog.update.microsoft.com/Search.aspx?q=AVerMedia+H830'
DEST=/lib/firmware
BASE=https://catalog.s.download.windowsupdate.com/c/msdownload/update/driver/drvs/2015/05
FILES=(
    20733576_16acf46c3685abec6bc09368baf128fb5fa1e99f.cab
    20733575_c3f81c7508926edf41135e2411e4e718e1236a53.cab
)
SUMS=(
    0190e25dd4b10ab84abab7e0f1a75e5c3c547fad384d562724ceae0517b103f3
    d931825e0afbedc373a1a08e5d0d323f26a07625ba7b5deb75370ffc9e8656bf
)

usage() {
    cat <<EOF
Usage: get-firmware.sh [--yes] [--file DRIVER] [--output DIR]

Gets the TV firmware for the AVerMedia H830 and installs it in $DEST.

  --yes          do not ask before downloading
  --file DRIVER  use this AVerPola.sys or .cab instead of downloading
  --output DIR   save the firmware in DIR instead of installing it
EOF
}

die() {
    echo "Error: $*" >&2
    exit 1
}

need() {
    command -v "$1" >/dev/null || die "$1 is missing, please install it"
}

value() {
    [[ ${2:-} && $2 != -* ]] || { echo "Error: $1 needs a value" >&2; usage >&2; exit 2; }
}

sum_ok() {
    [[ $(sha256sum <"$1") == "$2 "* ]]
}

notice() {
    local last="extracts the TV chip firmware from it and installs it in $DEST"
    if [[ $output ]]; then
        last="extracts the TV chip firmware from it and saves it in $output."
    elif [[ $sudo ]]; then
        last+=$'\n(asks for sudo).'
    else
        last+=.
    fi
    cat <<EOF
This downloads AVerMedia's Windows driver from Microsoft's update server,
$last

The firmware belongs to its makers. It is not part of this project and
not covered by its license. Microsoft's terms of use apply to the download:
https://www.microsoft.com/en-us/legal/terms-of-use

EOF
}

ask() {
    local answer=
    read -rp 'Continue? [y/N] ' answer || die 'no answer. Use --yes to run without questions'
    [[ $answer == [yY] || $answer == [yY][eE][sS] ]] || die 'cancelled, nothing was downloaded'
}

download() {
    local i progress=--progress-bar
    [[ -t 2 ]] || progress=-sS
    for i in "${!FILES[@]}"; do
        echo "Downloading ${FILES[i]}"
        if ! curl -fL $progress --connect-timeout 20 --speed-limit 1000 --speed-time 30 \
            --max-filesize 20000000 -o "$tmp/driver.cab" "$BASE/${FILES[i]}"; then
            echo 'Download failed' >&2
        elif ! sum_ok "$tmp/driver.cab" "${SUMS[i]}"; then
            echo 'Wrong checksum, file not used' >&2
        else
            return 0
        fi
    done
    die "no usable download. Get an H830 driver here and use --file:
$CATALOG"
}

unpack() {
    # Its warning about extra bytes is harmless: that is Microsoft's signature.
    if ! cabextract -qL -F AVerPola.sys -d "$tmp" "$1" >"$tmp/log" 2>&1; then
        cat "$tmp/log" >&2
        die "could not unpack $1"
    fi
    [[ -f $tmp/averpola.sys ]] || die "no AVerPola.sys in $1"
}

# A failed copy must not damage a firmware that is already there.
put() {
    local new=$1/.$NAME.$$
    if ! $sudo install -D -m 644 "$tmp/$NAME" "$new" || ! $sudo mv -fT "$new" "$1/$NAME"; then
        $sudo rm -f "$new" || true
        [[ $output ]] || echo 'To only save the firmware, use --output DIR' >&2
        die "could not write $1/$NAME"
    fi
}

yes= file= output=
while (($#)); do
    case $1 in
    --yes) yes=1 ;;
    --file) value "$@"; file=$2; shift ;;
    --output) value "$@"; output=$2; shift ;;
    -h | --help) usage; exit ;;
    *) usage >&2; exit 2 ;;
    esac
    shift
done

# Piped into bash there is no script folder, and any extract.py could get run.
[[ ${BASH_SOURCE[0]:-} ]] || die 'run this script as a file, not through a pipe'
here=$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")
[[ -f $here/extract.py ]] || die "extract.py is missing in $here"
need python3
need sha256sum
[[ -z $file || ( -f $file && -r $file ) ]] || die "cannot read $file"
sudo=
if [[ -z $output ]] && ((EUID)); then
    command -v sudo >/dev/null || die 'installing needs sudo. Run this as root or use --output DIR'
    sudo=sudo
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

if [[ -z $file ]]; then
    need curl
    need cabextract
    notice
    [[ $yes ]] || ask
    download
    file=$tmp/driver.cab
fi
if [[ $(head -c 4 "$file" | tr -d '\0') == MSCF ]]; then
    need cabextract
    unpack "$file"
    file=$tmp/averpola.sys
fi
python3 "$here/extract.py" "$file" "$tmp/$NAME"
sum_ok "$tmp/$NAME" "$NAME_SUM" || die 'wrong firmware checksum'
echo 'Firmware found, checksum OK'

if [[ $output ]]; then
    put "$output"
    echo "Saved $output/$NAME"
    exit
fi

put "$DEST"
echo "Installed $DEST/$NAME"
echo 'If the stick is plugged in, unplug it and plug it back in.'

if ! compgen -G "$DEST/$RADIO*" >/dev/null; then
    echo
    echo "Radio and sound also need $RADIO, which is missing."
    echo "It is in your distribution's linux-firmware package (Debian: firmware-misc-nonfree)."
fi
