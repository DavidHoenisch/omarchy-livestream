#!/bin/sh
# Build bin/rtmp-relay next to this script (needs libavformat from the system ffmpeg).
set -e
cd "$(dirname "$0")"
exec cc -O2 -Wall -Wextra -o rtmp-relay rtmp-relay.c \
  $(pkg-config --cflags --libs libavformat libavcodec libavutil)