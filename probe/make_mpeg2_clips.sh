#!/bin/bash
# WSL: MPEG-2 test clips (elementary streams) + FFmpeg's decode as raw NV12 (.ref.nv12) and framecrc, in probe/clips. Each
# clip covers one part of the format. MPEG-2's inverse DCT is not specified to the bit, so hardware is compared by the
# size of the difference (pmhwdec-test -r, probe/run_mpeg2.sh), not by checksum.
# FFmpeg cannot write field pictures: those clips are samples of FFmpeg's test suite, downloaded, not for redistribution.
set -euo pipefail
cd "$(dirname "$0")/clips"
SRC=mkv/bbb_h264_51.mkv
TEST="-f lavfi -i testsrc2=size=320x240:rate=30 -frames:v 60"
BBB="-ss 5 -i $SRC -an -r 25"
M2="-c:v mpeg2video -pix_fmt yuv420p"
FATE=https://fate-suite.ffmpeg.org/mpeg2
ref() { ffmpeg -loglevel error -y -i "$1.m2v" -fps_mode passthrough -pix_fmt nv12 -f rawvideo "$1.ref.nv12"
        ffmpeg -loglevel error -y -i "$1.m2v" -fps_mode passthrough -pix_fmt nv12 -f framecrc "$1.ref.crc"
        echo "$1: $(stat -c %s "$1.m2v") bytes, $(grep -vc '^#' "$1.ref.crc") pictures"; }
enc() { local name=$1; shift; [ -s "$name.m2v" ] || ffmpeg -loglevel error -y "$@" -f mpeg2video "$name.m2v"; ref "$name"; }
fate() { [ -s "$1.m2v" ] || { curl -sSfL -o "$1.src" "$FATE/$2"
             ffmpeg -loglevel error -y -i "$1.src" -map 0:v:0 -c copy -frames:v "$3" -f mpeg2video "$1.m2v"; rm "$1.src"; }
         ref "$1"; }
enc mpeg2_ip          $TEST $M2 -g 15 -bf 0 -b:v 1500k &
enc mpeg2_ipb         $TEST $M2 -g 15 -bf 2 -b:v 1500k &
enc mpeg2_interlaced  $TEST $M2 -g 15 -bf 2 -b:v 1500k -flags +ildct+ilme -top 1 &
enc mpeg2_tools       $TEST $M2 -g 12 -bf 2 -b:v 1500k -flags +ildct+ilme -top 0 -intra_vlc 1 -non_linear_quant 1 -alternate_scan 1 -dc 10 -qmax 28 &
enc mpeg2_odd_size    -f lavfi -i testsrc2=size=318x202:rate=30 -frames:v 40 $M2 -g 12 -bf 2 -q:v 4 &
enc mpeg2_dvd         $BBB -frames:v 100 -vf scale=720:576 $M2 -g 12 -bf 2 -b:v 6M -maxrate 9M -bufsize 1835k &
enc mpeg2_1080p       $BBB -frames:v 60 -vf scale=1920:1080 $M2 -g 15 -bf 2 -b:v 15M &
fate mpeg2_fields_ip  mpeg2_field_encoding.ts 40 &      # field pictures, bottom field first, no B
fate mpeg2_fields_ipb t.mpg 60 &                        # the same with B
fate mpeg2_fields_mix sony-ct3.bs 100 &                 # conformance stream: field and frame pictures, both field orders
fate mpeg2_422        xdcam8mp2-1s_small.ts 5 &         # 4:2:2: must be refused
wait
