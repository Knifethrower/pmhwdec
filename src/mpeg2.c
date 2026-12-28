// SPDX-License-Identifier: LGPL-2.1-or-later
/* MPEG-2 video (ISO/IEC 13818-2), Main profile 4:2:0, progressive and interlaced. The header parser serves both the
 * stateless backends (mpeg2_frame below) and Rockchip MPP (rkmpp.c: its own parser needs the stream cleaned up first).
 * Input: one frame per pmhwdec_send(), as containers store it; the two fields of a field-coded frame may come
 * together or in two calls. Pictures are coded out of order: an I or P picture is shown when the next one arrives,
 * B pictures right away. MPEG-1 (a sequence header without its extension) is refused. */
#include <stdlib.h>
#include <string.h>
#include "bits.h"
#include "codec.h"

enum { SC_PICTURE = 0x00, SC_SLICE_LAST = 0xaf, SC_SEQUENCE = 0xb3, SC_EXTENSION = 0xb5, SC_GOP = 0xb8 };
enum { EXT_SEQUENCE = 1, EXT_QUANT = 3, EXT_SEQ_SCALABLE = 5, EXT_PICTURE = 8 };

/* the default intra matrix in zigzag order (6.3.11); the non-intra one is flat 16 */
static const uint8_t default_intra[64] = {
     8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29,
    29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83,
};

/* offset of the next start code (00 00 01) at or after i, or size */
static int next_start(const uint8_t *d, int size, int i)
{
    for (; i + 4 <= size; i++) if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) return i;
    return size;
}

static int is_slice(int code) { return code > SC_PICTURE && code <= SC_SLICE_LAST; }

/* ---------------- headers ---------------- */
static void load_matrix(Bits *b, uint8_t *m) { for (int i = 0; i < 64; i++) m[i] = u(b, 8); }

static void sequence_header(Mpeg2Hdrs *h, Bits *b)
{
    memset(&h->seq, 0, sizeof h->seq);
    h->seq.ok = 1;
    h->seq.width = u(b, 12);
    h->seq.height = u(b, 12);
    u(b, 4 + 4 + 18 + 1);                           /* aspect ratio, frame rate, bit rate, marker */
    h->seq.vbv_size = u(b, 10);
    u(b, 1);                                        /* constrained_parameters_flag (MPEG-1) */
    if (u(b, 1)) load_matrix(b, h->intra); else memcpy(h->intra, default_intra, 64);
    if (u(b, 1)) load_matrix(b, h->non_intra); else memset(h->non_intra, 16, 64);
}

static void extension(Mpeg2Hdrs *h, Bits *b, int off)
{
    int id = u(b, 4);
    if (id == EXT_SEQUENCE) {
        h->seq.ext = 1;
        h->seq.profile_level = u(b, 8);
        h->seq.progressive = u(b, 1);
        h->seq.chroma_format = u(b, 2);
        h->seq.width |= u(b, 2) << 12;
        h->seq.height |= u(b, 2) << 12;
        u(b, 12 + 1);                               /* bit rate, marker */
        h->seq.vbv_size |= u(b, 8) << 10;
        h->seq.low_delay = u(b, 1);
    } else if (id == EXT_SEQ_SCALABLE) {
        h->seq.scalable = 1;
    } else if (id == EXT_QUANT) {
        if (u(b, 1)) load_matrix(b, h->intra);
        if (u(b, 1)) load_matrix(b, h->non_intra);
    } else if (id == EXT_PICTURE) {
        Mpeg2Pic *p = &h->pic;
        for (int i = 0; i < 4; i++) p->f_code[i >> 1][i & 1] = u(b, 4);
        p->dc_precision = u(b, 2);
        p->structure = u(b, 2);
        p->tff = u(b, 1);
        p->frame_pred_dct = u(b, 1);
        p->concealment_mv = u(b, 1);
        p->q_scale_type = u(b, 1);
        p->intra_vlc = u(b, 1);
        p->alt_scan = u(b, 1);
        p->repeat_first = u(b, 1);
        u(b, 1);                                    /* chroma_420_type */
        p->progressive = u(b, 1);
        p->ext_off = off;
    }
}

/* Is this picture the second field of the frame whose first field came last? Sets pic.second and pic.top_first. */
static void pair_fields(Mpeg2Hdrs *h)
{
    Mpeg2Pic *p = &h->pic;
    p->second = 0;
    if (p->structure == MPEG2_FRAME) { p->top_first = p->tff; h->first_field = 0; return; }
    p->second = h->first_field && h->first_field != p->structure && h->first_ref == p->temporal_ref &&
                (h->first_type == p->type || (h->first_type == MPEG2_I && p->type == MPEG2_P));
    p->top_first = (p->structure == MPEG2_TOP) != p->second;      /* the header's flag is always 0 in field pictures */
    h->first_field = p->second ? 0 : p->structure;
    h->first_type = p->type;
    h->first_ref = p->temporal_ref;
}

int mpeg2_next(Mpeg2Hdrs *h, const uint8_t *d, int size, int pos)
{
    memset(&h->pic, 0, sizeof h->pic);
    h->slices = h->slices_len = 0;
    int i = next_start(d, size, pos), have_pic = 0;
    while (i < size) {
        int code = d[i + 3], end = next_start(d, size, i + 4);
        if (h->slices_len && !is_slice(code)) break;              /* the picture is complete */
        Bits b = { d + i + 4, end - i - 4, 0 };
        if (is_slice(code)) {
            if (have_pic) {
                if (!h->slices_len) h->slices = i;
                h->slices_len = end - h->slices;
            }
        } else if (code == SC_SEQUENCE) {
            sequence_header(h, &b);
        } else if (code == SC_EXTENSION) {
            extension(h, &b, i + 4);
        } else if (code == SC_GOP) {
            u(&b, 25);                              /* time code */
            h->closed_gop = u(&b, 1);
        } else if (code == SC_PICTURE) {
            have_pic = 1;
            h->pic.temporal_ref = u(&b, 10);
            h->pic.type = u(&b, 3);
        }
        i = end;
    }
    if (h->slices_len && h->pic.structure) pair_fields(h);
    return i;
}

int mpeg2_supported(const Mpeg2Hdrs *h)
{
    const Mpeg2Seq *q = &h->seq;
    if (!q->ext) { LOG("mpeg2: MPEG-1 stream"); return 0; }
    if (q->chroma_format != 1 || q->scalable) { ERR("mpeg2: only 4:2:0, not scalable (chroma format %d)", q->chroma_format); return 0; }
    return 1;
}

int mpeg2_valid(const Mpeg2Hdrs *h)
{
    return h->seq.ok && h->seq.width && h->seq.height && h->pic.structure && h->pic.type >= MPEG2_I && h->pic.type <= MPEG2_B;
}

/* 0 progressive, 1 / 2 interlaced with the top / bottom field first */
int mpeg2_interlaced(const Mpeg2Pic *p)
{
    return p->structure == MPEG2_FRAME && p->progressive ? 0 : p->top_first ? 1 : 2;
}

/* ---------------- decoding order, references (stateless backends) ---------------- */
typedef struct Mpeg2State {
    Mpeg2Hdrs h;
    int ref[2];                 /* the last two I / P frames, [1] the newer one; -1 = none */
    int anchors, bs;            /* I / P frames so far, B frames since the last one: the display order */
    int cur_b;                  /* s->cur (its first field is decoded) is a B frame */
    int done;                   /* pictures of this access unit already decoded, when it is sent again */
} Mpeg2State;

void mpeg2_reset(SL *s)
{
    Mpeg2State *m = s->codec_state;
    m->ref[0] = m->ref[1] = -1;
    m->h.first_field = 0;
    m->done = 0;
}

void *mpeg2_new(void)
{
    Mpeg2State *m = calloc(1, sizeof *m);
    if (m) m->ref[0] = m->ref[1] = -1;
    return m;
}

void mpeg2_free(void *st) { free(st); }

/* the frame in s->cur is complete (or its second field never came) */
void mpeg2_end_picture(SL *s)
{
    Mpeg2State *m = s->codec_state;
    int cur = s->cur;
    s->cur = -1;
    if (m->h.first_field) { m->h.first_field = 0; s->slot[cur].corrupt = 1; }
    if (!m->cur_b) {
        m->ref[0] = m->ref[1];
        m->ref[1] = cur;
        for (int i = 0; i < s->nslots; i++) s->slot[i].ref = i == m->ref[0] || i == m->ref[1];
    }
    sl_queue(s, cur);
}

static int configure(SL *s, Mpeg2State *m)
{
    const Mpeg2Seq *q = &m->h.seq;
    Geom g;
    memset(&g, 0, sizeof g);
    g.codec = PMHWDEC_CODEC_MPEG2;
    g.width = ALIGN(q->width, 16);
    g.height = ALIGN(q->height, q->progressive ? 16 : 32);        /* whole macroblocks in each field */
    g.stride = g.width;
    g.coded_h = g.height;
    g.vis_w = q->width;
    g.vis_h = q->height;
    g.bit_depth = 8;
    g.nslots = 4 + SL_EXTRA_SLOTS + 1;              /* two references, the new frame, one waiting, the caller's, a spare */
    int changed = !s->configured || memcmp(&g, &s->geom, sizeof g);
    int rc = sl_configure(s, &g, q->low_delay ? 0 : 1);
    if (rc == PMHWDEC_OK && changed) { m->ref[0] = m->ref[1] = -1; s->need_key = 1; }
    return rc;
}

static int picture(SL *s, Mpeg2State *m, const uint8_t *d, int64_t pts)
{
    Mpeg2Pic *p = &m->h.pic;
    int b = p->type == MPEG2_B, second = p->second && s->cur >= 0;
    if (p->second && !second) return PMHWDEC_OK;    /* its first field was skipped or failed */
    if (!second) {
        int rc = configure(s, m);
        if (rc != PMHWDEC_OK) return rc;
        if (s->need_key && p->type != MPEG2_I) return PMHWDEC_OK;
        /* B frames before the second I / P frame after a seek have lost a reference, unless they only look back */
        if (b && (m->ref[1] < 0 || (m->ref[0] < 0 && !m->h.closed_gop))) return PMHWDEC_OK;
        int cur = sl_free_slot(s);
        if (cur < 0) { s->bump = 1; return PMHWDEC_AGAIN; }
        Slot *t = &s->slot[cur];
        t->corrupt = 0;
        t->pts = pts;
        t->interlaced = mpeg2_interlaced(p);
        if (b) { t->poc = m->anchors * 1024 + ++m->bs; } else { t->poc = ++m->anchors * 1024 + 1023; m->bs = 0; }
        s->cur = cur;
        m->cur_b = b;
    }
    Mpeg2Job j = { .h = &m->h, .cur = s->cur, .fwd = b ? m->ref[0] : m->ref[1], .bwd = b ? m->ref[1] : s->cur,
                   .data = d + m->h.slices, .len = m->h.slices_len };
    if (j.fwd < 0) j.fwd = j.bwd;
    int r = s->hw->mpeg2_picture(s->hwctx, &j);
    if (r < 0) {                                    /* no picture: the frames after it need a new I frame */
        s->cur = -1;
        m->h.first_field = 0;
        if (!b) s->need_key = 1;
        return PMHWDEC_ERROR;
    }
    s->need_key = 0;
    if (r > 0) s->slot[s->cur].corrupt = 1;
    if (!m->h.first_field) mpeg2_end_picture(s);
    return r > 0 ? PMHWDEC_ERROR : PMHWDEC_OK;
}

int mpeg2_frame(SL *s, const uint8_t *d, int size, int64_t pts)
{
    Mpeg2State *m = s->codec_state;
    int rc = PMHWDEC_OK, n = 0;
    for (int pos = 0; pos < size;) {
        int first_field = m->h.first_field, first_type = m->h.first_type, first_ref = m->h.first_ref;
        pos = mpeg2_next(&m->h, d, size, pos);
        if (!m->h.slices_len) break;
        if (n++ < m->done) {                        /* decoded before this access unit had to be sent again */
            m->h.first_field = first_field;
            continue;
        }
        if (!m->h.seq.ok) continue;                 /* started in the middle of a stream */
        if (!mpeg2_supported(&m->h)) return PMHWDEC_UNSUPPORTED;
        if (!mpeg2_valid(&m->h)) { m->h.first_field = first_field; rc = PMHWDEC_ERROR; continue; }
        if (s->cur >= 0 && !m->h.pic.second) {      /* the frame before has only one field */
            int f = m->h.first_field;
            m->h.first_field = 1;
            mpeg2_end_picture(s);
            m->h.first_field = f;
        }
        int r = picture(s, m, d, pts);
        if (r == PMHWDEC_AGAIN) {                   /* nothing of this picture was decoded: the caller sends it again */
            m->h.first_field = first_field;
            m->h.first_type = first_type;
            m->h.first_ref = first_ref;
            m->done = n - 1;
            return r;
        }
        if (r == PMHWDEC_UNSUPPORTED) return r;
        if (r == PMHWDEC_ERROR) rc = r;
    }
    m->done = 0;
    return rc;
}
