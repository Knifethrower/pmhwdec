// SPDX-License-Identifier: LGPL-2.1-or-later
/* cedar_stuck_test: the cedar backend's client when its helper stops answering (tools/cedar_stuck_test.sh runs it
 * with tools/fake_cedard.c as the helper). TrimUI Brick 2026-12-11: pmhwdec-cedard sat in uninterruptible sleep on
 * /dev/cedar_dev, and the client's waitpid() after SIGKILL never returned, so the game's video thread hung.
 *   cedar_stuck_test answer|hang|unkillable     (PMHWDEC_CEDARD, FAKE_CEDARD_STARTS set by the script)
 * Checks: the send that gets no answer returns PMHWDEC_UNSUPPORTED within the timeout plus the bounded exit waits;
 * afterwards the engine is not offered again (query fails, open fails, no new helper starts); a healthy helper is
 * closed at once. Exit status: the number of failed checks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "pmhwdec.h"

static int fails;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void check(int ok, const char *what, double v)
{
    printf("%s %s (%.3f)\n", ok ? "PASS" : "FAIL", what, v);
    if (!ok) fails++;
}

static int starts(void)
{
    FILE *f = fopen(getenv("FAKE_CEDARD_STARTS"), "r");
    int n = 0, c;
    if (!f) return 0;
    while ((c = fgetc(f)) != EOF) n += c == '\n';
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "answer";
    setenv("FAKE_CEDARD", mode, 1);
    setenv("PMHWDEC_BACKEND", "cedar", 1);
    setenv("PMHWDEC_SELFTEST", "0", 1);
    int healthy = !strcmp(mode, "answer");
    PmhwdecCaps caps;
    check(pmhwdec_query(PMHWDEC_CODEC_H264, &caps) == 0, "query before", 0);
    PmhwdecDecoder *d = pmhwdec_open(PMHWDEC_CODEC_H264, 1920, 1080);
    check(d != NULL, "open", 0);
    if (!d) return fails;
    static const uint8_t au[64] = { 0, 0, 0, 1, 0x65 };
    double t = now();
    int r = pmhwdec_send(d, au, sizeof au, 0);
    t = now() - t;
    if (healthy) check(r == PMHWDEC_OK && t < 0.5, "send answered at once", t);
    else if (!strcmp(mode, "hang")) check(r == PMHWDEC_UNSUPPORTED && t > 2.9 && t < 3.6, "send: no answer -> software after ~3 s, killed helper reaped", t);
    else check(r == PMHWDEC_UNSUPPORTED && t > 3.9 && t < 4.6, "send: no answer -> software after ~3 s + 1 s, unkillable helper left behind", t);
    t = now();
    pmhwdec_close(d);
    t = now() - t;
    check(t < 0.5, "close returns at once", t);
    int n = starts();
    t = now();
    int q = pmhwdec_query(PMHWDEC_CODEC_H264, &caps);
    PmhwdecDecoder *d2 = q == 0 ? pmhwdec_open(PMHWDEC_CODEC_H264, 1920, 1080) : NULL;
    t = now() - t;
    if (healthy) {
        check(q == 0 && d2 != NULL && starts() == n + 1, "engine still offered: query, open, one new helper", t);
    } else {
        check(q != 0 && starts() == n && t < 0.05, "engine not offered again: query fails, no new helper", t);
        check(pmhwdec_open(PMHWDEC_CODEC_HEVC, 1920, 1080) == NULL && starts() == n, "other codecs too: open fails, no new helper", 0);
    }
    if (d2) pmhwdec_close(d2);
    printf("%s: %d failed, %d helpers started\n", mode, fails, starts());
    return fails;
}
