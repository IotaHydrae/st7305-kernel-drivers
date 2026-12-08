#!/bin/sh
set -eu

if [ "$#" -lt 2 ] || [ "$#" -gt 4 ]; then
    echo "Usage: sh $0 CARD_DIRECTORY DIRTYFB [INTERVAL_SECONDS [ROUNDS]]" >&2
    echo "       sh $0 --text RAW_FILE DIRTYFB [SECONDS]" >&2
    exit 2
fi

if [ "$1" = --text ]; then
    if [ "$#" -lt 3 ]; then
        echo 'Missing text card or dirtyfb path' >&2
        exit 2
    fi
    text_card=$2
    dirtyfb=$3
    interval=${4:-30}
    rounds=1
    kind=text
else
    cards=$1
    dirtyfb=$2
    interval=${3:-7}
    rounds=${4:-18}
    kind=gray
fi
fb=${FB_DEVICE:-/dev/fb0}
drm=${DRM_DEVICE:-/dev/dri/card0}
mode=${DITHER_PATH:-/sys/bus/spi/devices/spi0.0/config/dither_type}
fb_sys=${FB_SYSFS:-/sys/class/graphics/fb0}

case $interval:$rounds in
    *[!0-9:]*|:*) echo 'Interval and rounds must be positive integers' >&2; exit 2 ;;
esac
if [ "$interval" -eq 0 ] || [ "$rounds" -eq 0 ]; then
    echo 'Interval and rounds must be positive integers' >&2
    exit 2
fi
check_card() {
    if [ "$(wc -c < "$1")" -ne 480000 ]; then
        echo "Invalid size: $1" >&2
        exit 1
    fi
}
if [ "$kind" = text ]; then
    check_card "$text_card"
else
    check_card "$cards/A.raw"
    check_card "$cards/B.raw"
fi
if [ "$(cat "$fb_sys/name")" != st7305drmfb ] ||
   [ "$(cat "$fb_sys/virtual_size")" != 300,400 ] ||
   [ "$(cat "$fb_sys/bits_per_pixel")" != 32 ] ||
   [ "$(cat "$fb_sys/stride")" != 1200 ]; then
    echo 'Expected a 300x400, 32-bit ST7305 framebuffer' >&2
    exit 1
fi
test -x "$dirtyfb"
original_mode=$(cat "$mode")
backup=$(mktemp -d "${TMPDIR:-/tmp}/st7305-gray.XXXXXX")
dd if="$fb" of="$backup/original.raw" bs=480000 count=1 2>/dev/null
if [ "$(wc -c < "$backup/original.raw")" -ne 480000 ]; then
    echo "Could not save framebuffer; backup directory: $backup" >&2
    exit 1
fi

restore() {
    rc=$?
    trap - EXIT HUP INT TERM
    if printf '%s\n' "$original_mode" > "$mode" &&
       dd if="$backup/original.raw" of="$fb" bs=480000 count=1 2>/dev/null &&
       "$dirtyfb" "$drm"; then
        rm -f "$backup/original.raw"
        rmdir "$backup"
        echo 'Framebuffer and dither mode restored'
    else
        echo "Restore failed; saved framebuffer: $backup/original.raw, original mode: $original_mode" >&2
        rc=1
    fi
    exit "$rc"
}
trap restore EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

round=0
while [ "$round" -lt "$rounds" ]; do
    if [ "$kind" = text ]; then
        variants=text
    else
        variants='A B'
    fi
    for card in $variants; do
        case $card in
            A) dither=2; frame=$cards/A.raw ;;
            B) dither=3; frame=$cards/B.raw ;;
            text) dither=0; frame=$text_card ;;
        esac
        printf '%s\n' "$dither" > "$mode"
        dd if="$frame" of="$fb" bs=480000 count=1 2>/dev/null
        "$dirtyfb" "$drm"
        echo "Showing $card (dither mode $dither)"
        sleep "$interval"
    done
    round=$((round + 1))
done
