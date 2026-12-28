#!/bin/bash
# Builds out/pmhwdec-test-kit.zip: "PMHWDEC Test.sh" + pmhwdec-test/ (pmhwdec-test with libpmhwdec linked in, Rockchip
# MPP, the test clips + FFmpeg references, run.sh, licenses) for testers. Unzip into the ports folder, run it from
# the front end (or `sh pmhwdec-test/run.sh` over SSH), send back ports/pmhwdec-report.txt.
set -euo pipefail
ZIP=${KIT_ZIP:-}   # optional output path (default out/pmhwdec-test-kit.zip)
TEST_ARCH=${KIT_ARCH:-aarch64}   # armhf: the 32-bit pmhwdec-test (ARCH=armhf build.sh) with the 64-bit pmhwdec-cedard
P=$(cd "$(dirname "$0")/.." && pwd)
O=$P/out/aarch64
W=$(mktemp -d)
K=$W/pmhwdec-test
mkdir -p "$K/clips" "$K/licenses"
cp "$P/kit/PMHWDEC Test.sh" "$W/"
cp "$P/kit/pmhwdec-test/run.sh" "$P/out/$TEST_ARCH/pmhwdec-test" "$O/pmhwdec-cedard" "$K/"   # pmhwdec-cedard: the Allwinner decoder (GPL helper)
[ -f "$P/out/$TEST_ARCH/mpp/librockchip_mpp.so" ] && cp "$P/out/$TEST_ARCH/mpp/librockchip_mpp.so" "$K/"   # found next to pmhwdec-test
for f in seq_p_cavlc.h264 seq_b_pyramid.h264 seq_720p_temporal.h264 h264_slices.h264 bbb_h264.h264 \
         hevc_intra.hevc hevc_pb.hevc hevc_pb_wpp.hevc hevc_slices.hevc hevc_720p_10bit.hevc bbb8.hevc bbb10.hevc \
         vp8_inter.ivf vp8_altref.ivf vp8_tokens.ivf vp8_segments.ivf vp8_profile1.ivf vp8_profile2.ivf vp8_profile3.ivf \
         vp8_odd_size.ivf vp8_720p.ivf vp8_1080p.ivf mpeg2_ipb.m2v mpeg2_interlaced.m2v; do
    cp "$P/probe/clips/$f" "$K/clips/"
    case $f in *.m2v) head -c 2764800 "$P/probe/clips/${f%.*}.ref.nv12" > "$K/clips/${f%.*}.ref.nv12"; continue ;; esac   # 24 frames
    [ -f "$P/probe/clips/${f%.*}.ref.crc" ] && cp "$P/probe/clips/${f%.*}.ref.crc" "$K/clips/"
done
cp "$P/LICENSE" "$K/licenses/LICENSE.pmhwdec.txt"
cp "$P/rkmpp/LICENSE.mpp.txt" "$K/licenses/LICENSE.mpp.txt" 2>/dev/null || true
cp "$P/licenses/LICENSE.libvpx.txt" "$K/licenses/"
echo "$(date +%Y-%m-%d) $(md5sum "$P/out/$TEST_ARCH/pmhwdec-test" | cut -c1-8)" > "$K/VERSION"
chmod 755 "$W" "$K" "$W/PMHWDEC Test.sh" "$K/run.sh" "$K/pmhwdec-test" "$K/pmhwdec-cedard"
ZIP=${ZIP:-$P/out/pmhwdec-test-kit.zip}
rm -f "$ZIP"
( cd "$W" && zip -qr -X "$ZIP" . )
rm -rf "$W"
ls -la "$ZIP"
unzip -l "$ZIP" | tail -1
