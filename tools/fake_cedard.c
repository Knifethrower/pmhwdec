// SPDX-License-Identifier: LGPL-2.1-or-later
/* A stand-in pmhwdec-cedard for cedar_stuck_test: speaks cedar_ipc.h on fd 3, says yes to QUERY and OPEN (1920x1088,
 * 8-bit), and then, per FAKE_CEDARD:
 *   answer      SEND gets PMHWDEC_OK, GET "no picture"; exits on EOF (a healthy helper)
 *   hang        never answers the first SEND (sleeps; SIGKILL ends it); FAKE_CEDARD_HANG_AT=<n>: the n-th SEND instead
 *               (2: after the parameter sets, at the first picture, as on the TrimUI Brick)
 *   unkillable  as hang, but first takes the saved and real uid of its setuid-root file (setresuid 0), so the test's
 *               own user cannot kill it: kill() fails with EPERM, standing in for a helper in uninterruptible sleep
 * Every start appends a line to $FAKE_CEDARD_STARTS (the test counts helpers). */
#define _GNU_SOURCE                     /* setresuid */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "cedar_ipc.h"

static int read_full(int fd, void *p, size_t n)
{
    char *b = p;
    while (n) {
        ssize_t r = read(fd, b, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        b += r; n -= r;
    }
    return 0;
}

int main(void)
{
    const char *mode = getenv("FAKE_CEDARD") ? getenv("FAKE_CEDARD") : "answer";
    const char *log = getenv("FAKE_CEDARD_STARTS");
    if (log) { FILE *f = fopen(log, "a"); if (f) { fprintf(f, "%d %s\n", (int)getpid(), mode); fclose(f); } }
    if (!strcmp(mode, "unkillable") && setresuid(0, 0, 0)) { perror("fake_cedard: setresuid (install it setuid root)"); return 1; }
    int hang_at = getenv("FAKE_CEDARD_HANG_AT") ? atoi(getenv("FAKE_CEDARD_HANG_AT")) : 1, sends = 0;
    CdReq q;
    static char payload[1 << 20];
    while (read_full(3, &q, sizeof q) == 0) {
        if (q.op == CD_SEND && q.len) {
            if (q.len > sizeof payload || read_full(3, payload, q.len)) return 1;
        }
        CdRep rep = { 0 };
        switch (q.op) {
        case CD_QUERY: rep.max_width = 1920; rep.max_height = 1088; rep.max_bit_depth = 8; break;
        case CD_OPEN: break;
        case CD_SEND:
            if (strcmp(mode, "answer") && ++sends >= hang_at) for (;;) pause();
            rep.status = 0;
            break;
        case CD_GET: rep.status = 0; break;
        case CD_PUT: continue;                 /* no reply */
        case CD_FLUSH: break;
        default: return 1;
        }
        if (send(3, &rep, sizeof rep, MSG_NOSIGNAL) != (ssize_t)sizeof rep) return 1;
    }
    return 0;
}
