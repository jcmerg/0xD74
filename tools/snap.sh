#!/bin/sh
# Grab one still frame from a camera pointed at the radio's display.
#   tools/snap.sh [out.jpg] [device]
# device: AVFoundation video device name or index (default: $SNAP_DEV or "OBS Virtual Camera").
# List devices: ffmpeg -f avfoundation -list_devices true -i ""
out=${1:-captures/snap.jpg}
dev=${2:-${SNAP_DEV:-OBS Virtual Camera}}
# skip the first frames: many cameras deliver dark/unfocused frames right after opening
exec ffmpeg -nostdin -hide_banner -loglevel error -f avfoundation -framerate 30 -i "$dev" \
    -vf "select=gte(n\,15)" -frames:v 1 -q:v 3 -y "$out"
