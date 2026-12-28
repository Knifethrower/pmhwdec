#!/bin/sh
# Device side: the MPEG-2 clips against FFmpeg's frames: pmhwdec-test, the clips and their .ref.nv12 in one folder. Leaves the decoder nodes' permissions
# alone (reruns as root through sudo where it needs no password). Usage: sh run_mpeg2.sh [clip ...]
cd "$(dirname "$0")" || exit 1
if [ "$(id -u)" != 0 ] && sudo -n true 2>/dev/null; then exec sudo -n sh "$0" "$@"; fi
for p in /proc/[0-9]*; do
    if ls -l "$p/fd" 2>/dev/null | grep -qE "cedar_dev|mpp_service|vpu_service|rkvdec"; then echo "engine in use by $(cat "$p/comm"): not testing"; exit 2; fi
done
export LD_LIBRARY_PATH=$PWD PMHWDEC_LOG=1
rm -f /tmp/pmhwdec-selftest.*
./pmhwdec-test -q 2>&1 | sort | uniq -c | head -30
[ $# -gt 0 ] || set -- $(ls *.m2v | sed 's/\.m2v$//')
for c in "$@"; do
    for f in "" -f; do
        case "$f$c" in -f*fields*) ;; -f*) continue ;; esac       # field by field: only field-coded clips differ
        timeout 60 ./pmhwdec-test $f -r "$c.ref.nv12" "$c.m2v" > out.log 2> err.log
        rc=$?
        echo "== $c $f (exit $rc) $(grep -c CORRUPT out.log) corrupt, $(grep -cE 'TFF|BFF' out.log) interlaced"
        grep -E "^(RESULT|COMPARE)" out.log | sed 's/ per frame:/\n        per frame:/'
        grep -vE "self-test|using" err.log | sort | uniq -c | sort -rn | head -4
        # shown in the order they were sent? pts = access unit number, so B pictures go back
        sed -n 's/^FRAME.*pts \([0-9]*\) .*/\1/p' out.log | head -10 | tr '\n' ' '; echo
    done
done
dmesg 2>/dev/null | grep -iE "vpu|vdec|mpp|cedar|hantro|oops|paging request" | tail -4
