/*
 * mini-ueventd: stand-in for KitKat's ueventd when KitKat runs in a container
 * (new mount + pid namespace, chroot) on top of the running stock Android.
 *
 * The real ueventd "coldboots" by writing "add" to every /sys/.../uevent,
 * which would replay uevents to the host's ueventd/vold as well. Instead this
 * creates the few character devices KitKat needs from sysfs, marks coldboot
 * done and then sleeps.
 *
 * Built static with the NDK (arm64), so it does not depend on KitKat libc.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

struct rule {
    const char *klass;   /* /sys/class/<klass> */
    const char *only;    /* only this device name (NULL: all) */
    mode_t mode;
    uid_t uid;
    gid_t gid;
};

#define AID_SYSTEM 1000
#define AID_GRAPHICS 1003
#define AID_INPUT 1004
#define AID_AUDIO 1005
#define AID_LOG 1007

static const struct rule rules[] = {
    { "mem",  "null",       0666, 0, 0 },
    { "mem",  "zero",       0666, 0, 0 },
    { "mem",  "full",       0666, 0, 0 },
    { "mem",  "random",     0666, 0, 0 },
    { "mem",  "urandom",    0666, 0, 0 },
    { "mem",  "kmsg",       0622, 0, 0 },
    { "tty",  "tty",        0666, 0, 0 },
    { "tty",  "ptmx",       0666, 0, 0 },
    { "misc", "ashmem",     0666, 0, 0 },
    { "misc", "uinput",     0660, AID_SYSTEM, AID_INPUT },
    { "misc", "hw_random",  0440, AID_SYSTEM, AID_SYSTEM },
    { "drm",  NULL,         0666, AID_SYSTEM, AID_GRAPHICS },
    { "input", NULL,        0660, 0, AID_INPUT },
};

static void mkdirs(const char *path)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(buf, 0755);
            *p = '/';
        }
    }
}

/* Reads DEVNAME= from the device's uevent file (falls back to the dir name). */
static void devname(const char *sysdir, const char *fallback, char *out, size_t len)
{
    char path[512], line[256];
    snprintf(out, len, "%s", fallback);
    snprintf(path, sizeof(path), "%s/uevent", sysdir);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "DEVNAME=", 8)) {
            line[strcspn(line, "\n")] = 0;
            snprintf(out, len, "%s", line + 8);
            break;
        }
    }
    fclose(f);
}

static void make_node(const struct rule *r, const char *name)
{
    char sysdir[512], path[512], node[256], buf[32];
    unsigned maj, min;

    snprintf(sysdir, sizeof(sysdir), "/sys/class/%s/%s", r->klass, name);
    snprintf(path, sizeof(path), "%s/dev", sysdir);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = 0;
    if (sscanf(buf, "%u:%u", &maj, &min) != 2)
        return;

    devname(sysdir, name, node, sizeof(node));
    snprintf(path, sizeof(path), "/dev/%s", node);
    mkdirs(path);
    unlink(path);
    if (mknod(path, S_IFCHR | r->mode, makedev(maj, min)) < 0) {
        fprintf(stderr, "mini-ueventd: mknod %s: %s\n", path, strerror(errno));
        return;
    }
    chmod(path, r->mode);
    chown(path, r->uid, r->gid);
}

int main(void)
{
    umask(0);
    for (size_t i = 0; i < sizeof(rules) / sizeof(rules[0]); i++) {
        const struct rule *r = &rules[i];
        if (r->only) {
            make_node(r, r->only);
            continue;
        }
        char dir[128];
        snprintf(dir, sizeof(dir), "/sys/class/%s", r->klass);
        DIR *d = opendir(dir);
        if (!d)
            continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] != '.')
                make_node(r, de->d_name);
        }
        closedir(d);
    }
    symlink("/dev/binderfs/binder", "/dev/binder");
    close(open("/dev/.coldboot_done", O_WRONLY | O_CREAT, 0000));
    for (;;)
        pause();
}
