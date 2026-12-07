/*
 * kkns: start KitKat's init in a new mount namespace, chrooted into ROOT, with
 * all mounts private so nothing KitKat mounts leaks back to the host Android.
 * The stock kernel has no CONFIG_PID_NS, so KitKat's init is an ordinary
 * process here, not PID 1.  usage: kkns ROOT
 */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s ROOT [args]\n", argv[0]);
        return 2;
    }
    if (unshare(CLONE_NEWNS) < 0) {
        perror("unshare");
        return 1;
    }
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0) {
        perror("make-rprivate /");
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        if (chroot(argv[1]) < 0 || chdir("/") < 0) {
            perror("chroot");
            _exit(1);
        }
        char *args[] = { "/init", NULL };
        execv("/init", args);
        perror("exec /init");
        _exit(1);
    }
    printf("kkns: KitKat init is host pid %d\n", pid);
    fflush(stdout);
    int status;
    waitpid(pid, &status, 0);
    printf("kkns: init exited, status 0x%x\n", status);
    return 0;
}
