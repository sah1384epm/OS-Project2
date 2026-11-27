#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static long nforks = 0;

static void logev(char c, pid_t a, pid_t b) {
    const char* p = getenv("FORKSHIM_LOG");
    if (!p) return;
    int fd = open(p, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd < 0) return;
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%c %d %d\n", c, (int)a, (int)b);
    if (write(fd, buf, n) < 0) {}
    close(fd);
}

pid_t fork(void) {
    static pid_t (*real)(void);
    if (!real) real = (pid_t (*)(void))dlsym(RTLD_NEXT, "fork");
    long idx = ++nforks;
    pid_t p = real();
    if (p == 0) {
        const char* mp = getenv("FORKSHIM_MAIN_PID");
        pid_t mainpid = mp ? (pid_t)atoi(mp) : 0;
        int from_main = mainpid && getppid() == mainpid;
        const char* fs = getenv("FORKSHIM_FAIL_STAGE");
        if (fs && from_main && atol(fs) == idx) _exit(5);
        const char* fw = getenv("FORKSHIM_FAIL_WORKER");
        if (fw && mainpid && !from_main && atol(fw) == idx) _exit(7);
        const char* j = getenv("FORKSHIM_JITTER_US");
        if (j && mainpid && !from_main) { srand((unsigned)getpid()); usleep(rand() % atoi(j)); }
        nforks = 0;
    } else if (p > 0) {
        logev('F', getpid(), p);
    }
    return p;
}

pid_t waitpid(pid_t pid, int* st, int opt) {
    static pid_t (*real)(pid_t, int*, int);
    if (!real) real = (pid_t (*)(pid_t, int*, int))dlsym(RTLD_NEXT, "waitpid");
    pid_t r = real(pid, st, opt);
    if (r > 0) logev('W', getpid(), r);
    return r;
}
