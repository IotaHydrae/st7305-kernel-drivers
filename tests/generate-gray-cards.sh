#!/bin/sh
set -eu

if [ "$#" -ne 2 ]; then
    echo "Usage: sh $0 FONT.ttf OUTPUT_DIRECTORY" >&2
    exit 2
fi

font=$1
out=$2
mkdir -p "$out"

convert -size 300x400 xc:white -colorspace gray -font "$font" \
    -fill black -pointsize 13 \
    -annotate +16+58 'GRAY RAMP  0 - 255' \
    -annotate +16+161 'GRAY PATCHES' \
    -annotate +16+258 'NEAR BLACK     NEAR WHITE' \
    -annotate +16+346 'White background and fine text' \
    -pointsize 10 -annotate +16+366 'Aa Bb Cc   0123456789   Black on white' \
    -fill '#101010' -draw 'rectangle 16,270 143,326' \
    -fill '#efefef' -draw 'rectangle 156,270 283,326' \
    -fill '#202020' -draw 'rectangle 16,174 48,226' \
    -fill '#404040' -draw 'rectangle 49,174 81,226' \
    -fill '#606060' -draw 'rectangle 82,174 115,226' \
    -fill '#808080' -draw 'rectangle 116,174 149,226' \
    -fill '#a0a0a0' -draw 'rectangle 150,174 182,226' \
    -fill '#c0c0c0' -draw 'rectangle 183,174 215,226' \
    -fill '#e0e0e0' -draw 'rectangle 216,174 249,226' \
    -fill '#f8f8f8' -draw 'rectangle 250,174 283,226' \
    \( -size 69x268 gradient:black-white -rotate 90 -flop \) \
    -geometry +16+67 -composite "$out/pattern.png"

for variant in A B; do
    case $variant in
        A) title='A   BAYER 16x16' ;;
        B) title='B   BLUE NOISE 32x32' ;;
    esac
    convert "$out/pattern.png" -font "$font" -fill black -pointsize 20 \
        -annotate +16+31 "$title" "$out/$variant.png"
    convert "$out/$variant.png" -colorspace sRGB -alpha off -depth 8 \
        "rgba:$out/$variant.raw"
done
