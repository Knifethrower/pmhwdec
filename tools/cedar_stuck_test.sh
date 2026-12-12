#!/bin/bash
# The cedar client when its helper stops answering (tools/cedar_stuck_test.c with tools/fake_cedard.c), on the PC:
# WSL, x86_64, as root for the set-up only. In a mount namespace of its own: a tmpfs /dev holding /dev/cedar_dev (an
# empty file: the client only checks it is there) and /dev/null, a tmpfs holding the fake helper setuid root (its
# "unkillable" mode), then the three modes as the calling user (setpriv): answer, hang, unkillable. Leaves nothing.
#   sudo bash tools/cedar_stuck_test.sh [libpmhwdec.a]   (default: build the tree's own, ARCH=x86_64 into a temp dir)
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
U=${SUDO_UID:?run with sudo}; G=${SUDO_GID:?}
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
LIB=${1:-}
CFLAGS="-O2 -Wall -Wextra -I$HERE/include -I$HERE/src"
if [ -z "$LIB" ]; then
  mkdir -p "$W/obj"
  for s in pmhwdec selftest stateless h264 hevc vp8 cedar_client rkmpp v4l2req v4l2m2m; do
    clang $CFLAGS -fPIC -I$HERE/src/uapi -I"${MPP_INC:-$(getent passwd "$U" | cut -d: -f6)/pmhwdec/mpp/inc}" -c "$HERE/src/$s.c" -o "$W/obj/$s.o" || exit 1
  done
  llvm-ar rcs "$W/libpmhwdec.a" "$W"/obj/*.o; LIB=$W/libpmhwdec.a
fi
mkdir -p "$W/bin"
clang $CFLAGS -o "$W/fake_cedard" "$HERE/tools/fake_cedard.c" || exit 1
clang $CFLAGS -o "$W/cedar_stuck_test" "$HERE/tools/cedar_stuck_test.c" "$LIB" -lpthread -ldl || exit 1
chmod 755 "$W" "$W/cedar_stuck_test"
unshare -m sh -s "$W" "$U" "$G" <<'EOF'
W=$1; U=$2; G=$3
mount --make-rprivate /
mount -t tmpfs -o mode=755 dev /dev && mknod -m 666 /dev/null c 1 3 && : > /dev/cedar_dev && chmod 666 /dev/cedar_dev || exit 1
mount -t tmpfs -o mode=755 bin "$W/bin" && cp "$W/fake_cedard" "$W/bin/pmhwdec-cedard" && chmod 4755 "$W/bin/pmhwdec-cedard" || exit 1
fails=0
for mode in answer hang unkillable; do
  echo "== $mode"
  : > "$W/starts.$mode"; chmod 666 "$W/starts.$mode"
  PMHWDEC_LOG=1 PMHWDEC_CEDARD="$W/bin/pmhwdec-cedard" FAKE_CEDARD_STARTS="$W/starts.$mode" \
    timeout 30 setpriv --reuid="$U" --regid="$G" --clear-groups "$W/cedar_stuck_test" "$mode" 2>&1
  r=$?; [ $r = 124 ] && echo "FAIL $mode: no result in 30 s (the client hangs)"; [ $r != 0 ] && fails=$((fails + 1))
done
for p in /proc/[0-9]*; do [ "$(readlink $p/exe 2>/dev/null)" = "$W/bin/pmhwdec-cedard" ] && kill -KILL ${p#/proc/}; done   # the unkillable one
echo "modes failed: $fails"
exit $fails
EOF
