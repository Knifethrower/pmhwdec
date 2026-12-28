/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* PC test of the MPEG-2 parser and picture order without hardware: a fake decoder behind the stateless core checks
 * every job's slots, then every clip runs whole, field by field and with random damage (build with ASan + UBSan:
 * tools/mpeg2_pc_test.sh). Prints per clip: pictures sent, frames out, whether they came out in display order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codec.h"

static uint8_t *mem;
static int nslots, jobs, bad, slot_type[MAX_SLOTS];
static int fake_query(PmhwdecCodec c, PmhwdecCaps *caps) { (void)c; memset(caps, 0, sizeof *caps); caps->max_width = 1920; caps->max_height = 1088; caps->max_bit_depth = 8; return 0; }
static void *fake_open(PmhwdecCodec c) { (void)c; return &jobs; }
static int fake_configure(void *hw, const Geom *g) { (void)hw; nslots = g->nslots; memset(slot_type, 0, sizeof slot_type); return 0; }
static int fake_picture(void *hw, const Mpeg2Job *j)
{
    (void)hw;
    const Mpeg2Pic *p = &j->h->pic;
    static volatile unsigned sum;
    for (int i = 0; i < j->len; i++) sum += j->data[i];         /* ASan: inside the input? */
    int ok = j->cur >= 0 && j->cur < nslots && j->fwd >= 0 && j->fwd < nslots && j->bwd >= 0 && j->bwd < nslots && j->len > 4;
    if (ok && p->type == MPEG2_B) ok = j->fwd != j->cur && j->bwd != j->cur && slot_type[j->fwd] != MPEG2_B && slot_type[j->bwd] != MPEG2_B;
    if (ok && !p->second) slot_type[j->cur] = p->type;
    if (!ok) bad++;
    jobs++;
    return 0;
}
static void fake_export(void *hw, int slot, PmhwdecPicture *pic) { (void)hw; (void)slot; pic->plane[0] = pic->plane[1] = mem; }
static void fake_close(void *hw) { (void)hw; }
static const HwOps fake = { .name = "fake", .query = fake_query, .open = fake_open, .configure = fake_configure,
                            .mpeg2_picture = fake_picture, .export_pic = fake_export, .close = fake_close };
int pmhwdec_selftest_depth_allowed(const char *b, PmhwdecCodec c, int d) { (void)b; (void)c; (void)d; return 1; }
int pmhwdec_log_on = 0;

/* display position of each access unit, from temporal references (one per GOP) */
static int64_t display[100000];
static int frames, disorder;
static int64_t last;
static void drain(const Backend *be, void *d)
{
    PmhwdecPicture pic;
    while (be->get(d, &pic) == 1) {
        if (display[pic.pts] <= last) disorder++;
        last = display[pic.pts];
        frames++;
        be->put(d, &pic);
    }
}

static int run(const uint8_t *f, int n, int split)
{
    const Backend *be = pmhwdec_stateless_backend(&fake);
    void *d = be->open(PMHWDEC_CODEC_MPEG2, 0, 0);
    int au = 0, gop = 0, start = 0, slices = 0, structure = 0, first = 0, tref = 0, rc = 0;
    frames = jobs = bad = disorder = 0;
    last = -1;
    for (int i = 0; i <= n && au < 99999; i++) {
        int end = i + 4 > n;
        if (!end && (f[i] || f[i + 1] || f[i + 2] != 1)) continue;
        int code = end ? 0 : f[i + 3];
        if (!end && code >= 1 && code <= 0xaf) { slices = 1; continue; }
        if (slices) {
            int more = structure != 3 && structure && !first;     /* a first field */
            display[au] = (int64_t)gop * 4096 + tref;
            if (end || split || !more) {
                uint8_t *copy = malloc(i - start);              /* its own block: reads past the end show up */
                memcpy(copy, f + start, i - start);
                int r, tries = 0;
                while ((r = be->send(d, copy, i - start, au)) == PMHWDEC_AGAIN && tries++ < 50) drain(be, d);
                if (r == PMHWDEC_AGAIN) { printf("STUCK "); bad++; }
                free(copy);
                rc = r;
                drain(be, d);
                start = i;
                if (!(split && more)) au++;
            }
            first = more;
            slices = 0;
        }
        if (end) break;
        if (code == 0xb8) gop++;
        if (code == 0 && i + 5 < n) tref = f[i + 4] << 2 | f[i + 5] >> 6;
        if (code == 0xb5 && i + 7 <= n && f[i + 4] >> 4 == 8) structure = f[i + 6] & 3;
    }
    be->send(d, NULL, 0, 0);
    drain(be, d);
    be->flush(d);
    be->close(d);
    return rc;
}

int main(int argc, char **argv)
{
    int fail = 0, rounds = argc > 1 ? atoi(argv[1]) : 100;
    mem = calloc(1, 1920 * 1088);
    for (int a = 2; a < argc; a++) {
        FILE *fp = fopen(argv[a], "rb");
        if (!fp) { perror(argv[a]); return 1; }
        fseek(fp, 0, SEEK_END);
        int n = ftell(fp);
        rewind(fp);
        uint8_t *f = malloc(n), *g = malloc(n);
        if (fread(f, 1, n, fp) != (size_t)n) return 1;
        fclose(fp);
        for (int split = 0; split < 2; split++) {
            int rc = run(f, n, split);
            printf("%-34s %s: %d pictures, %d frames, %d out of order, %d bad jobs, last result %d\n",
                   strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a], split ? "by field" : "whole   ", jobs, frames, disorder, bad, rc);
            fail |= bad || disorder;
        }
        srand(1);
        int m = n > 200000 ? 200000 : n, worst = 0;
        for (int r = 0; r < rounds; r++) {
            memcpy(g, f, m);
            for (int k = 0; k < 1 + r % 60; k++) {
                int at = rand() % m;
                if (r & 1) for (int t = 0; t < m - 8 && (g[at] || g[(at + 1) % m] || g[(at + 2) % m] != 1); t++) at = (at + 1) % m;
                g[(at + (r & 1 ? 3 + rand() % 8 : 0)) % m] = rand();     /* odd rounds hit the headers */
            }
            run(g, m, r >> 1 & 1);
            if (bad > worst) worst = bad;
        }
        printf("%-34s %d damaged runs, bad jobs %d\n", "", rounds, worst);
        fail |= worst > 0;
        free(f);
        free(g);
    }
    puts(fail ? "FAIL" : "PASS");
    return fail;
}
