/*
 * kklogd: a stand-in for logd's write socket, for the stock (Android 12+)
 * helpers in the stock tree. liblog sends each entry as a datagram to
 * /dev/socket/logdw; this prints them as "P/tag(pid): msg" to stdout (or to
 * the file given), and errors (minus known noise) also to /dev/kmsg.
 *
 * Build: aarch64-linux-android24-clang -O2 -static -o kklogd kklogd.c
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <signal.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    /* detach from the adb shell / init session */
    if (fork() > 0)
        return 0;
    setsid();
    signal(SIGHUP, SIG_IGN);
    FILE *out = argc > 1 ? fopen(argv[1], "a") : stdout;
    if (!out) { perror(argv[1]); return 1; }
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strcpy(a.sun_path, "/dev/socket/logdw");
    unlink(a.sun_path);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { perror("bind"); return 1; }
    chmod(a.sun_path, 0222);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof(one));
    static const char pri[] = "??VDIWEFS";
    for (;;) {
        unsigned char buf[5000];
        char cbuf[CMSG_SPACE(sizeof(struct ucred))];
        struct iovec iov = { buf, sizeof(buf) - 1 };
        struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf,
                            .msg_controllen = sizeof(cbuf) };
        ssize_t n = recvmsg(fd, &m, 0);
        if (n < 12) continue;
        buf[n] = 0;
        int pid = 0;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        if (c && c->cmsg_type == SCM_CREDENTIALS)
            pid = ((struct ucred *)CMSG_DATA(c))->pid;
        /* header: u8 log id, u16 tid, u32 sec, u32 nsec */
        if (buf[0] == 2 || buf[0] == 7) continue; /* events / security: binary */
        unsigned char p = buf[11];
        const char *tag = (const char *)buf + 12;
        const char *msg = tag + strlen(tag) + 1;
        if (msg >= (const char *)buf + n) msg = "";
        char line[4200];
        snprintf(line, sizeof(line), "%c/%s(%d): %s", p < 9 ? pri[p] : '?', tag, pid, msg);
        size_t l = strlen(line);
        while (l && line[l - 1] == '\n') line[--l] = 0;
        fprintf(out, "%s\n", line);
        fflush(out);
        /* known noise without diag, ATS (QACT tuning) or a /data delta file */
        static const char *quiet[] = { "Diag_Lib", "ATS", "COFI", "AR Data Logger", NULL };
        int noisy = !strncmp(msg, "ats_init", 8);
        for (int i = 0; quiet[i]; i++)
            if (!strcmp(tag, quiet[i]))
                noisy = 1;
        if (p >= 6 && !noisy) {
            FILE *k = fopen("/dev/kmsg", "w");
            if (k) { fprintf(k, "stock: %s\n", line); fclose(k); }
        }
    }
}
