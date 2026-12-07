/*
 * kkchroot: run a command inside the read-only stock Android tree that
 * kkstock.sh assembles (KitKat toolbox has no chroot).
 *
 *   kkchroot [-d LOGFILE] [-u UID,GID[,GROUP...]] ROOT CMD [ARGS...]
 *
 * -d detaches first (new session, stdio to LOGFILE), so the command outlives
 * the adb shell or init script that started it. ROOT "/" runs a KitKat
 * command that way. -u drops to that user and groups after the chroot (as
 * init's "user"/"group" would; no capabilities are kept).
 *
 * Build: aarch64-linux-android24-clang -O2 -static -o kkchroot kkchroot.c
 */
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *log = NULL;
    if (argc > 2 && !strcmp(argv[1], "-d")) {
        log = argv[2];
        argv += 2;
        argc -= 2;
    }
    const char *user = NULL;
    if (argc > 2 && !strcmp(argv[1], "-u")) {
        user = argv[2];
        argv += 2;
        argc -= 2;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: kkchroot [-d LOGFILE] [-u UID,GID[,GROUP...]] ROOT CMD [ARGS...]\n");
        return 2;
    }
    if (log) {
        if (fork() > 0)
            return 0;
        setsid();
        signal(SIGHUP, SIG_IGN);
        int fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); }
    }
    if (strcmp(argv[1], "/")) {
        if (chroot(argv[1]) < 0 || chdir("/") < 0) {
            perror(argv[1]);
            return 1;
        }
        /* KitKat paths mean nothing in the stock tree (and are 32-bit) */
        unsetenv("LD_LIBRARY_PATH");
        unsetenv("BOOTCLASSPATH");
        setenv("PATH", "/vendor/bin:/system/bin", 1);
        setenv("ANDROID_ROOT", "/system", 1);
        setenv("ANDROID_DATA", "/data", 1);
    }
    if (user) {
        gid_t g[33];
        int n = 0;
        char *u = strdup(user), *t, *sp;
        for (t = strtok_r(u, ",", &sp); t && n < 33; t = strtok_r(NULL, ",", &sp))
            g[n++] = atoi(t);
        if (n < 2) { fprintf(stderr, "-u UID,GID[,GROUP...]\n"); return 2; }
        if (setgroups(n - 2, g + 2) < 0 || setgid(g[1]) < 0 || setuid(g[0]) < 0) {
            perror("drop privileges");
            return 1;
        }
    }
    execv(argv[2], argv + 2);
    perror(argv[2]);
    return 127;
}
