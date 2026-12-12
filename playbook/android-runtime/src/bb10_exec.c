#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/procmgr.h>
#include <unistd.h>

/*
 * Grant inheritable QNX PROCMGR_ADN_NONROOT abilities before exec so BB10
 * Android runtime daemons (epolld, binder, logd, android_resmgr, init) retain
 * resmgr_attach / pathspace / setuid permissions after dropping from root to
 * their Android service UIDs.
 */
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s cmd [args...]\n", argv[0]);
        return 1;
    }
    const unsigned base = PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_INHERIT_YES;
    /* Grant every supported QNX 6.5/6.6 non-root ability (0..41), including KEYDATA (30) for binder dup_chid */
    for (unsigned aid = 0; aid <= 41; aid++) {
        (void)procmgr_ability(0, base | aid, PROCMGR_AID_EOL);
    }
    execvp(argv[1], &argv[1]);
    fprintf(stderr, "bb10_exec: execvp(%s) failed: %s\n", argv[1], strerror(errno));
    return 127;
}
