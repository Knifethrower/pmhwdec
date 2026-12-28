"""Patches MPP's MPEG-2 parser: in field pictures it ignores top_field_first and guesses which field comes first from
statistics, so a stream that mixes frame and field pictures, or both field orders, loses frames ("frame alloc failed,
need reset"). src/rkmpp.c knows the order and writes it into that bit (send_mpeg2), so read it. Standard streams have 0
there: only for use with libpmhwdec.
usage: python3 patch_m2v_fields.py <mpp source dir>   (idempotent)"""
import pathlib
import sys

path = pathlib.Path(sys.argv[1]) / "mpp" / "codec" / "dec" / "m2v" / "m2vd_parser.c"
src = path.read_text(encoding="utf-8")
MARK = "/* pmhwdec: top_field_first set by the caller */"
if MARK in src:
    print("m2vd_parser.c already patched")
    sys.exit(0)
start = "    if (ctx->pic_code_ext_head.picture_structure == M2VD_PIC_STRUCT_FRAME)\n        ctx->pic_code_ext_head.top_field_first            = m2vd_read_bits(bx, 1);\n"
end = "    ctx->pic_code_ext_head.frame_pred_frame_dct       = m2vd_read_bits(bx, 1);\n"
assert src.count(start) == 1 and src.count(end) == 1, "anchor not found: MPP changed, check m2vd_parser.c"
a, b = src.index(start), src.index(end)
assert a < b < a + 1200, "MPP changed, check m2vd_parser.c"
src = src[:a] + "    " + MARK + "\n    ctx->pic_code_ext_head.top_field_first            = m2vd_read_bits(bx, 1);\n" + src[b:]
path.write_text(src, encoding="utf-8", newline="\n")
print("m2vd_parser.c patched")
