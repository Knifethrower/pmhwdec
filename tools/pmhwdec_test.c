// SPDX-License-Identifier: LGPL-2.1-or-later
/* pmhwdec-test: decodes an Annex-B H.264 / HEVC file, an IVF VP8 file or an MPEG-2 video elementary stream through the public pmhwdec API only.
 * Prints one line per picture in OUTPUT order: "FRAME <n> 0 <n> <pts> ... adler=<hex>" (FFmpeg framecrc's adler32 of
 * the visible NV12), so `ffmpeg -i f -pix_fmt nv12 -f framecrc` compares line by line (probe/compare_crc.py).
 * Usage: pmhwdec-test [-c h264|hevc|mpeg2] [-f] [-n max_access_units] [-o first_frames.nv12 -d count] [-r reference.nv12] file
 *        (-f: send the two fields of a field-coded MPEG-2 frame one by one; -r: how far the frames are from another
 *        decoder's, for as many frames as that file has: MPEG-2 is not specified to the bit)
 *        pmhwdec-test -q      (capabilities only) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "pmhwdec.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static uint32_t adler(const uint8_t *p, int n, uint32_t s)
{
    uint32_t a = s & 0xffff, c = s >> 16;
    for (int i = 0; i < n; i++) { a = (a + p[i]) % 65521; c = (c + a) % 65521; }
    return c << 16 | a;
}

/* is this NAL the start of a new access unit, given the current AU already has a picture (VCL) NAL? */
static int au_start(int hevc, const uint8_t *nal, int len)
{
    if (len < 3) return 0;
    if (!hevc) {
        int t = nal[0] & 0x1f;
        if (t == 1 || t == 5) return nal[1] & 0x80;           /* first_mb_in_slice == 0 */
        return t == 6 || t == 7 || t == 8 || t == 9 || (t >= 14 && t <= 18);
    }
    int t = nal[0] >> 1 & 0x3f;
    if (t <= 31) return nal[2] & 0x80;                         /* first_slice_segment_in_pic_flag */
    return t == 32 || t == 33 || t == 34 || t == 35 || t == 39 || (t >= 41 && t <= 44) || (t >= 48 && t <= 55);
}
static int is_vcl(int hevc, const uint8_t *nal) { return hevc ? (nal[0] >> 1 & 0x3f) <= 31 : ((nal[0] & 0x1f) == 1 || (nal[0] & 0x1f) == 5); }

static int frames, speed_only;
static double get_time, copy_time;
static FILE *dump;
static int dump_left;
static uint8_t *copybuf, *refbuf;
static FILE *ref;
static int ref_frames, ref_max, ref_worst;           /* compared so far, largest difference, frame with the largest error */
static double ref_mse;                               /* of that frame */

static void compare(int size)
{
    if (fread(refbuf, 1, size, ref) != (size_t)size) { fclose(ref); ref = NULL; return; }
    int64_t sum = 0;
    for (int i = 0; i < size; i++) {
        int d = abs(copybuf[i] - refbuf[i]);
        if (d > ref_max) ref_max = d;
        sum += d * d;
    }
    double mse = (double)sum / size;
    if (mse > ref_mse) { ref_mse = mse; ref_worst = frames; }
    ref_frames++;
}

static void drain(PmhwdecDecoder *d)
{
    PmhwdecPicture pic;
    for (;;) {
        double t0 = now();
        int r = pmhwdec_get(d, &pic);
        get_time += now() - t0;
        if (r != 1) break;
        if (speed_only) { frames++; pmhwdec_put(d, &pic); continue; }   /* -s: decode throughput only */
        /* copy-out, as a CPU consumer would do it (whole rows from possibly uncached memory) */
        t0 = now();
        int w = pic.width, h = pic.height;
        uint8_t *dst = copybuf;
        for (int y = 0; y < h; y++, dst += w) memcpy(dst, pic.plane[0] + (pic.top + y) * pic.stride[0] + pic.left, w);
        for (int y = 0; y < h / 2; y++, dst += w) memcpy(dst, pic.plane[1] + (pic.top / 2 + y) * pic.stride[1] + pic.left, w);
        copy_time += now() - t0;
        uint32_t ad = adler(copybuf, w * h * 3 / 2, 0);
        if (ref) compare(w * h * 3 / 2);
        if (dump && dump_left > 0) { fwrite(copybuf, 1, w * h * 3 / 2, dump); dump_left--; }
        printf("FRAME %d 0 %d pts %lld %dx%d%s%s adler=%08x\n", frames, frames, (long long)pic.pts, w, h, pic.corrupt ? " CORRUPT" : "",
               pic.interlaced == 1 ? " TFF" : pic.interlaced == 2 ? " BFF" : "", ad);
        frames++;
        pmhwdec_put(d, &pic);
    }
}

static void print_result(int errors, int aus, int agains, double send_time, double total)
{
    printf("RESULT %s access_units=%d frames=%d send_errors=%d agains=%d per frame: send %.2f ms, get %.3f ms, copy-out %.2f ms, total %.2f ms (%.1f fps)\n",
           errors ? "ERRORS" : "OK", aus, frames, errors, agains, send_time * 1e3 / (frames ? frames : 1),
           get_time * 1e3 / (frames ? frames : 1), copy_time * 1e3 / (frames ? frames : 1), total * 1e3 / (frames ? frames : 1),
           frames / (total > 0 ? total : 1));
    if (ref_frames) printf("COMPARE %d frames: largest difference %d, worst frame %d with a mean squared error of %.4f\n", ref_frames, ref_max, ref_worst, ref_mse);
}

/* the next access unit of a stream without NAL units: 1 = found (*at, *len; *pos moves past it) */
typedef int (*NextAu)(const uint8_t *f, long n, long *pos, long *at, long *len);

/* VP8 in IVF: a 32-byte file header (its length at offset 6), then a 12-byte header before each frame */
static int next_ivf(const uint8_t *f, long n, long *pos, long *at, long *len)
{
    if (*pos + 12 > n) return 0;
    const uint8_t *h = f + *pos;
    *len = h[0] | h[1] << 8 | h[2] << 16 | (long)h[3] << 24;
    *at = *pos + 12;
    *pos = *at + *len;
    return *pos <= n;
}

static int split_fields;

/* MPEG-2: a frame's headers and slices; the second field picture of a field-coded frame comes along */
static int next_mpeg2(const uint8_t *f, long n, long *pos, long *at, long *len)
{
    int first = 0, slices = 0, structure = 0;
    long i = *pos;
    *at = *pos;
    for (; i + 4 <= n; i++) {
        if (f[i] || f[i + 1] || f[i + 2] != 1) continue;
        int code = f[i + 3];
        if (code >= 1 && code <= 0xaf) { slices = 1; continue; }
        if (slices) {
            if (split_fields || structure == 3 || first) break;
            first = structure;
            slices = 0;
        }
        if (code == 0xb5 && i + 7 <= n && f[i + 4] >> 4 == 8) structure = f[i + 6] & 3;
    }
    if (i + 4 > n) i = n;
    *pos = i;
    *len = i - *at;
    return slices;
}

static int run_plain(PmhwdecCodec codec, NextAu next, long pos, const uint8_t *f, long n, int max_au)
{
    PmhwdecDecoder *d = pmhwdec_open(codec, 0, 0);
    if (!d) { printf("RESULT NOHW no hardware decoder\n"); return 1; }
    printf("backend %s\n", pmhwdec_backend_name(d));
    double send_time = 0, t_start = now();
    int aus = 0, errors = 0, agains = 0;
    for (long at, len; aus < max_au && next(f, n, &pos, &at, &len);) {
        double t0 = now();
        int r, stuck = 0, before = frames;
        while ((r = pmhwdec_send(d, f + at, (int)len, aus)) == PMHWDEC_AGAIN) {
            send_time += now() - t0;
            agains++;
            drain(d);
            if (frames == before && ++stuck > 20000) { printf("RESULT STUCK: the decoder never takes access unit %d\n", aus); return 4; }
            t0 = now();
        }
        send_time += now() - t0;
        if (r == PMHWDEC_UNSUPPORTED) {
            printf("RESULT UNSUPPORTED after %d access units, %d frames (use software for this stream)\n", aus, frames);
            pmhwdec_close(d);
            return 3;
        }
        if (r != PMHWDEC_OK) errors++;
        aus++;
        drain(d);
    }
    pmhwdec_send(d, NULL, 0, 0);
    drain(d);
    double total = now() - t_start;
    pmhwdec_close(d);
    if (dump) fclose(dump);
    print_result(errors, aus, agains, send_time, total);
    return errors ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *path = NULL, *codec_name = NULL, *dump_path = NULL, *ref_path = NULL;
    int max_au = 1 << 30, query = 0;
    dump_left = 3;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) codec_name = argv[++i];
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) max_au = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) dump_path = argv[++i];
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) dump_left = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) ref_path = argv[++i];
        else if (!strcmp(argv[i], "-q")) query = 1;
        else if (!strcmp(argv[i], "-s")) speed_only = 1;
        else if (!strcmp(argv[i], "-f")) split_fields = 1;
        else path = argv[i];
    }
    if (query) {
        const char *names[] = { "H.264", "HEVC", "VP9", "VP8", "MPEG-2" };
        for (int c = 0; c < PMHWDEC_CODEC_COUNT; c++) {
            PmhwdecCaps caps;
            if (pmhwdec_query(c, &caps)) printf("%s: no hardware\n", names[c]);
            else printf("%s: %s, up to %dx%d, %d-bit\n", names[c], caps.backend, caps.max_width, caps.max_height, caps.max_bit_depth);
        }
        return 0;
    }
    if (!path) { fprintf(stderr, "usage: %s [-c h264|hevc|mpeg2] [-f] [-n max_au] [-o dump.nv12 -d n] [-r ref.nv12] file | -q\n", argv[0]); return 2; }
    int hevc = codec_name ? !strcmp(codec_name, "hevc") : (strstr(path, ".hevc") || strstr(path, ".h265") || strstr(path, ".265"));
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *es = malloc(n);
    if (!es || fread(es, 1, n, f) != (size_t)n) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(f);
    if (dump_path) dump = fopen(dump_path, "wb");
    if (ref_path && !(ref = fopen(ref_path, "rb"))) { perror(ref_path); return 1; }
    copybuf = malloc(4096 * 2304 * 3 / 2);
    refbuf = malloc(4096 * 2304 * 3 / 2);
    if (n > 32 && !memcmp(es, "DKIF", 4)) return run_plain(PMHWDEC_CODEC_VP8, next_ivf, es[6] | es[7] << 8, es, n, max_au);
    if (codec_name ? !strcmp(codec_name, "mpeg2") : strstr(path, ".m2v") != NULL) return run_plain(PMHWDEC_CODEC_MPEG2, next_mpeg2, 0, es, n, max_au);

    PmhwdecDecoder *d = pmhwdec_open(hevc ? PMHWDEC_CODEC_HEVC : PMHWDEC_CODEC_H264, 0, 0);
    if (!d) { printf("RESULT NOHW no hardware decoder\n"); return 1; }
    printf("backend %s\n", pmhwdec_backend_name(d));

    /* NAL units: start code position (incl. a 4th zero byte) and payload position */
    long cap = 1024, cnt = 0, *st = malloc(cap * sizeof *st), *pay = malloc(cap * sizeof *pay);
    for (long i = 0; i + 3 <= n; i++) {
        if (!(es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 1)) continue;
        if (cnt == cap) { cap *= 2; st = realloc(st, cap * sizeof *st); pay = realloc(pay, cap * sizeof *pay); }
        st[cnt] = i > 0 && es[i - 1] == 0 ? i - 1 : i;
        pay[cnt++] = i + 3;
        i += 2;
    }
    double send_time = 0, t_start = now();
    int aus = 0, errors = 0, agains = 0;
    long au_begin = cnt ? st[0] : 0;
    int has_vcl = 0;
    for (long k = 0; k <= cnt && aus < max_au; k++) {
        int boundary = k == cnt;
        if (!boundary) {
            long len = (k + 1 < cnt ? st[k + 1] : n) - pay[k];
            if (has_vcl && au_start(hevc, es + pay[k], (int)len)) boundary = 1;
        }
        if (boundary && has_vcl) {
            long end = k < cnt ? st[k] : n;
            double t0 = now();
            int r;
            int stuck = 0, before = frames;
            while ((r = pmhwdec_send(d, es + au_begin, (int)(end - au_begin), aus)) == PMHWDEC_AGAIN) {
                send_time += now() - t0;
                agains++;
                drain(d);
                if (frames == before && ++stuck > 20000) { printf("RESULT STUCK: the decoder never takes access unit %d\n", aus); return 4; }
                t0 = now();
            }
            send_time += now() - t0;
            if (r == PMHWDEC_UNSUPPORTED) {
                printf("RESULT UNSUPPORTED after %d access units, %d frames (use software for this stream)\n", aus, frames);
                pmhwdec_close(d);
                return 3;
            }
            if (r != PMHWDEC_OK) errors++;
            aus++;
            drain(d);
            au_begin = end;
            has_vcl = 0;
        }
        if (k < cnt && is_vcl(hevc, es + pay[k])) has_vcl = 1;
    }
    pmhwdec_send(d, NULL, 0, 0);
    drain(d);
    double total = now() - t_start;
    pmhwdec_close(d);
    if (dump) fclose(dump);
    print_result(errors, aus, agains, send_time, total);
    return errors ? 1 : 0;
}
