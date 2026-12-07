/*
 * kkshim: first-stage /init for booting KitKat natively on diting (phase P3).
 *
 * The bootloader concatenates the stock vendor_boot ramdisk (kernel modules in
 * /lib/modules) with our boot ramdisk (KitKat root, this shim as /init and
 * KitKat's own init as /init.kk). KitKat's init knows nothing about kernel
 * modules, so this shim:
 *   1. mounts proc/sys/devtmpfs,
 *   2. loads the modules recovery would load (modules.load.recovery), which
 *      brings up display (msm_drm), USB (dwc3-msm) and friends,
 *   3. logs to /dev/kmsg and to /dev/kmsg-backed pstore,
 *   4. mounts /data (opcust) and, if present, /system from the free tail of
 *      super (see mount_system),
 *   5. unmounts what it mounted and execs /init.kk as PID 1.
 *
 * Static arm64 binary, built with the NDK.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/klog.h>
#include <linux/reboot.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/dm-ioctl.h>

#define MODDIR "/lib/modules"

static int kmsg = -1;
static int oops_fd = -1;   /* oops partition, for the log dump */
static void dump_log(const char *why);
static int pmsg = -1;   /* ramoops pmsg: survives a warm reset */
static int verbose = 1;

static void klog(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n = snprintf(buf, sizeof(buf), "<6>kkshim: ");
    va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(buf))
        n = sizeof(buf) - 1;
    if (kmsg >= 0)
        write(kmsg, buf, n);
    if (pmsg >= 0)
        write(pmsg, buf + 3, n - 3);   /* without the <6> prefix */
}

/* Returns the options for a module from modules.options lines of the form
 * "options <name> <opts...>", or "". */
static const char *module_options(const char *opts_file, const char *name)
{
    static char line[1024];
    FILE *f = fopen(opts_file, "r");
    if (!f)
        return "";
    size_t len = strlen(name);
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        if (strncmp(line, "options ", 8))
            continue;
        char *p = line + 8;
        if (!strncmp(p, name, len) && p[len] == ' ') {
            fclose(f);
            return p + len + 1;
        }
    }
    fclose(f);
    return "";
}

/* modules.blocklist: "blocklist <name>" lines; those are never loaded. */
/* goodix_core: vendor_boot's build lacks diting's touch panel
 * (xiaomi,l12-spi); kkshim loads the vendor_dlkm one from /kk/modules. */
static char blocklist[128][64];
static int nblock;

static void read_blocklist(void)
{
    FILE *f = fopen(MODDIR "/modules.blocklist", "r");
    char line[128];
    /* The stock list has exactly 64 entries; keep a slot for ours. */
    snprintf(blocklist[nblock++], sizeof(blocklist[0]), "goodix_core");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f) && nblock < 127) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "blocklist ", 10))
            snprintf(blocklist[nblock++], sizeof(blocklist[0]), "%s", line + 10);
    }
    fclose(f);
}

static int blocked(const char *name)
{
    for (int i = 0; i < nblock; i++)
        if (!strcmp(blocklist[i], name))
            return 1;
    return 0;
}

static int nfail;
static void modname(const char *file, char *out, size_t len);
static char cmdline[8192];

static int load_ko(const char *path, const char *name, const char *file);

static int load_module(const char *file)
{
    char path[256], name[128];
    snprintf(path, sizeof(path), MODDIR "/%s", file);

    /* module name = basename without .ko, '-' -> '_' */
    snprintf(name, sizeof(name), "%s", file);
    char *dot = strstr(name, ".ko");
    if (dot)
        *dot = 0;
    for (char *c = name; *c; c++)
        if (*c == '-')
            *c = '_';

    if (blocked(name))
        return 0;
    return load_ko(path, name, file);
}

static int load_ko(const char *path, const char *name, const char *file)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        klog("open %s: %s\n", path, strerror(errno));
        return -1;
    }
    /* modprobe passes "<module>.<param>=<value>" from the kernel command
     * line to the module (e.g. msm_drm.dsi_display0 picks the panel). */
    char opts[1024];
    snprintf(opts, sizeof(opts), "%s", module_options(MODDIR "/modules.options", name));
    {
        char copy[sizeof(cmdline)], *save;
        snprintf(copy, sizeof(copy), "%s", cmdline);
        for (char *t = strtok_r(copy, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
            char *dot = strchr(t, '.');
            char *eq = strchr(t, '=');
            if (!dot || (eq && eq < dot))
                continue;
            *dot = 0;
            char mn[128];
            modname(t, mn, sizeof(mn));
            if (strcmp(mn, name))
                continue;
            size_t ol = strlen(opts);
            snprintf(opts + ol, sizeof(opts) - ol, "%s%s", ol ? " " : "", dot + 1);
        }
    }
    if (opts[0])
        klog("options %s: %s\n", name, opts);
    if (verbose)
        klog("load %s\n", file);
    int r = syscall(__NR_finit_module, fd, opts, 0);
    int err = errno;
    close(fd);
    if (r < 0 && err != EEXIST) {
        nfail++;
        klog("finit_module %s: %s\n", file, strerror(err));
        return -1;
    }
    return 0;
}


/* A small modprobe: modules.dep ("/lib/modules/a.ko: /lib/modules/b.ko ...")
 * and modules.softdep ("softdep a pre: b c post: d") are read into memory
 * once; load_with_deps() loads soft "pre" deps, hard deps (deepest first), the
 * module itself and soft "post" deps, trying each module only once. */
static char *depbuf, *softbuf;

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = calloc(1, len + 2);
    b[0] = '\n';
    fread(b + 1, 1, len, f);
    fclose(f);
    return b;
}

static void read_deps(void)
{
    depbuf = slurp(MODDIR "/modules.dep");
    softbuf = slurp(MODDIR "/modules.softdep");
}

/* module name: basename without .ko, '-' -> '_' */
static void modname(const char *file, char *out, size_t len)
{
    const char *b = strrchr(file, '/');
    snprintf(out, len, "%s", b ? b + 1 : file);
    char *dot = strstr(out, ".ko");
    if (dot)
        *dot = 0;
    for (char *c = out; *c; c++)
        if (*c == '-')
            *c = '_';
}

/* Finds the .ko file of a module name (either spelling) in modules.dep. */
static int file_of(const char *name, char *out, size_t len)
{
    char want[128];
    modname(name, want, sizeof(want));
    for (char *l = depbuf; l && (l = strstr(l, "\n" MODDIR "/")); l++) {
        char file[128], n[128];
        const char *f = l + strlen("\n" MODDIR "/");
        size_t k = strcspn(f, ":");
        if (k >= sizeof(file))
            continue;
        memcpy(file, f, k);
        file[k] = 0;
        modname(file, n, sizeof(n));
        if (!strcmp(n, want)) {
            snprintf(out, len, "%s", file);
            return 0;
        }
    }
    return -1;
}

static char tried[600][64];
static int ntried;

static int was_tried(const char *name)
{
    for (int i = 0; i < ntried; i++)
        if (!strcmp(tried[i], name))
            return 1;
    if (ntried < 600)
        snprintf(tried[ntried++], sizeof(tried[0]), "%s", name);
    return 0;
}

static void load_with_deps(const char *file, int depth);

/* Loads the soft dependencies of `name` listed after "pre:" or "post:". */
static void load_softdeps(const char *name, const char *which, int depth)
{
    if (!softbuf)
        return;
    for (char *l = softbuf; (l = strstr(l, "\nsoftdep ")); l++) {
        char line[512], n[128];
        size_t k = strcspn(l + 1, "\n");
        if (k >= sizeof(line))
            continue;
        memcpy(line, l + 1, k);
        line[k] = 0;
        char *save, *t = strtok_r(line, " ", &save);   /* "softdep" */
        t = strtok_r(NULL, " ", &save);                /* module */
        if (!t)
            continue;
        modname(t, n, sizeof(n));
        if (strcmp(n, name))
            continue;
        int on = 0;
        while ((t = strtok_r(NULL, " ", &save))) {
            if (!strcmp(t, "pre:") || !strcmp(t, "post:")) {
                on = !strcmp(t, which);
                continue;
            }
            char f[128];
            if (on && file_of(t, f, sizeof(f)) == 0)
                load_with_deps(f, depth + 1);
        }
    }
}

static void load_with_deps(const char *file, int depth)
{
    char name[128];
    modname(file, name, sizeof(name));
    if (depth > 16 || blocked(name) || was_tried(name))
        return;
    load_softdeps(name, "pre:", depth);
    char key[160];
    snprintf(key, sizeof(key), "\n" MODDIR "/%s:", file);
    char *line = depbuf ? strstr(depbuf, key) : NULL;
    if (line) {
        char deps[4096];
        line += strlen(key);
        size_t n = strcspn(line, "\n");
        if (n >= sizeof(deps))
            n = sizeof(deps) - 1;
        memcpy(deps, line, n);
        deps[n] = 0;
        /* modprobe order: the last listed dependency is the most basic */
        char *names[128], *save;
        int cnt = 0;
        for (char *t = strtok_r(deps, " ", &save); t && cnt < 128; t = strtok_r(NULL, " ", &save))
            names[cnt++] = t;
        for (int i = cnt - 1; i >= 0; i--) {
            const char *b = strrchr(names[i], '/');
            load_with_deps(b ? b + 1 : names[i], depth + 1);
        }
    }
    load_module(file);
    load_softdeps(name, "post:", depth);
}

static void load_modules(const char *list)
{
    FILE *f = fopen(list, "r");
    if (!f) {
        klog("no %s: %s\n", list, strerror(errno));
        return;
    }
    char line[256];
    int ok = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#')
            continue;
        load_with_deps(line, 0);
        ok++;
    }
    fclose(f);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    klog("modules from %s: %d listed, %d failures so far, %ld ms\n", list, ok, nfail,
         (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000));
}

/* devtmpfs names disks /dev/sdXN; modules such as block2mtd (cmdline
 * block2mtd=/dev/block/sda15) expect Android's /dev/block/<name>. */
static void make_block_nodes(void)
{
    mkdir("/dev/block", 0755);
    DIR *d = opendir("/sys/class/block");
    if (!d)
        return;
    struct dirent *de;
    int n = 0;
    while ((de = readdir(d))) {
        char path[256], buf[32];
        unsigned maj, min;
        if (de->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "/sys/class/block/%s/dev", de->d_name);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        ssize_t len = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (len <= 0)
            continue;
        buf[len] = 0;
        if (sscanf(buf, "%u:%u", &maj, &min) != 2)
            continue;
        snprintf(path, sizeof(path), "/dev/block/%s", de->d_name);
        if (mknod(path, S_IFBLK | 0600, makedev(maj, min)) == 0)
            n++;
    }
    closedir(d);
    klog("created %d /dev/block nodes\n", n);
}

static void wait_for(const char *path, int seconds)
{
    for (int i = 0; i < seconds * 10 && access(path, F_OK); i++)
        usleep(100000);
}

/* Dead man's switch: if nobody creates /dev/.kk_keep (e.g. over adb) within
 * DEADLINE seconds, reboot. A clean restart makes mtdoops (block2mtd on the
 * oops partition, printk.always_kmsg_dump=1) save the kernel log, which can
 * be read back from the stock Android. */
#define DEADLINE 90
#define LOGSLOT (2 << 20)   /* first 2 MiB record slot of the oops partition */

/* Opens the oops partition for the log dump, but only if sysfs confirms that
 * this block device really is the partition named "oops". */
static int open_oops(const char *blk)
{
    char path[128], line[128];
    int ok = 0;
    snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", blk);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f))
        if (!strcmp(line, "PARTNAME=oops\n"))
            ok = 1;
    fclose(f);
    if (!ok) {
        klog("%s is not the oops partition, no log dump\n", blk);
        return -1;
    }
    snprintf(path, sizeof(path), "/dev/block/%s", blk);
    return open(path, O_RDWR | O_CLOEXEC);
}

/* Appends "pid state comm" for every process to buf. */
static size_t dump_ps(char *buf, size_t cap)
{
    size_t n = snprintf(buf, cap, "\n==== processes ====\n");
    DIR *d = opendir("/proc");
    if (!d)
        return n + snprintf(buf + n, cap - n, "(no /proc)\n");
    struct dirent *de;
    while ((de = readdir(d)) && n < cap - 256) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9')
            continue;
        char path[64], st[256] = "";
        snprintf(path, sizeof(path), "/proc/%s/stat", de->d_name);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        ssize_t len = read(fd, st, sizeof(st) - 1);
        close(fd);
        if (len > 0) {
            st[len] = 0;
            n += snprintf(buf + n, cap - n, "%s", st);
        }
    }
    closedir(d);
    return n;
}

/* Writes the kernel log and a process list to the first record slot of the
 * oops partition (stock Android reads it back with dd). */
static int sysrq_fd = -1;

/* The stock mtdoops keeps 8 records of 2 MiB (u32 count, u32 magic, text)
 * and at boot erases the slot after the newest one. Write two slots past the
 * newest record so that the dump survives the next stock boot. */
#define MTDOOPS_MAGIC 0x5d005d00
static int slot = -1;

static int log_slot(void)
{
    if (slot >= 0)
        return slot;
    unsigned best = 0;
    int bestpos = 0;
    for (int i = 0; i < 8; i++) {
        unsigned hdr[2];
        if (pread(oops_fd, hdr, sizeof(hdr), (off_t)i * LOGSLOT) != sizeof(hdr))
            continue;
        if (hdr[1] == MTDOOPS_MAGIC && hdr[0] != 0xffffffff && hdr[0] >= best) {
            best = hdr[0];
            bestpos = i;
        }
    }
    slot = (bestpos + 2) % 8;
    klog("newest oops record %u in slot %d, log goes to slot %d\n", best, bestpos, slot);
    return slot;
}

static void dump_log(const char *why)
{
    if (strncmp(why, "periodic", 8))
        klog("saving the log: %s\n", why);
    if (oops_fd < 0)
        return;
    char *buf = calloc(1, LOGSLOT);
    size_t n = snprintf(buf, LOGSLOT, "KKLOG1 %s\n", why);
    int r = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, NULL, 0);
    char *k = malloc(r > 0 ? r : 1);
    int kn = r > 0 ? klogctl(3 /* SYSLOG_ACTION_READ_ALL */, k, r) : 0;
    size_t room = LOGSLOT - 64 * 1024 - n;   /* keep 64 KiB for ps */
    if (kn > (int)room) {                     /* keep the newest part */
        memcpy(buf + n, k + kn - room, room);
        n += room;
    } else if (kn > 0) {
        memcpy(buf + n, k, kn);
        n += kn;
    }
    n += dump_ps(buf + n, LOGSLOT - n - 16);
    n += snprintf(buf + n, LOGSLOT - n, "\n==== end ====\n");
    ssize_t w = pwrite(oops_fd, buf, LOGSLOT, (off_t)log_slot() * LOGSLOT);
    fsync(oops_fd);
    if (strncmp(why, "periodic", 8))
        klog("log dump: %zu bytes, write %zd\n", n, w);
    free(k);
    free(buf);
}

static void save_and_reboot(const char *why)
{
    dump_log(why);
    sync();
    /* If the orderly restart hangs in device shutdown, force it. */
    if (fork() == 0) {
        sleep(20);
        klog("orderly reboot hung, sysrq-b\n");
        if (sysrq_fd >= 0)
            write(sysrq_fd, "b", 1);
        _exit(1);
    }
    reboot(RB_AUTOBOOT);
    for (;;)
        pause();
}

/* The shim stays PID 1 and runs KitKat's init as its child (KitKat's init
 * does not need to be PID 1; phase P2 ran it that way). If it dies, or if
 * nobody creates /dev/.kk_keep (e.g. over adb) within DEADLINE seconds, save
 * the log and reboot. Reaps every orphan meanwhile. */
static void supervise(pid_t kk)
{
    int kept = 0;
    char why[128];
    for (int t = 0;; t++) {
        int st;
        pid_t p;
        while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
            if (p != kk)
                continue;
            if (WIFSIGNALED(st))
                snprintf(why, sizeof(why), "init.kk killed by signal %d", WTERMSIG(st));
            else
                snprintf(why, sizeof(why), "init.kk exited with %d", WEXITSTATUS(st));
            save_and_reboot(why);
        }
        if (!kept && access("/dev/.kk_keep", F_OK) == 0) {
            kept = 1;
            klog("/dev/.kk_keep found, staying up\n");
        }
        if (t % 10 == 5) {
            snprintf(why, sizeof(why), "periodic, t=%d s", t);
            dump_log(why);
        }
        if (!kept && t == DEADLINE) {
            snprintf(why, sizeof(why), "no /dev/.kk_keep after %d s", DEADLINE);
            save_and_reboot(why);
        }
        sleep(1);
    }
}


/* The GKI kernel has no devtmpfs: build /dev by hand like Android's
 * first-stage init does. */
static void mknod_sys(const char *sysdev, const char *node, mode_t mode)
{
    char buf[32];
    unsigned maj, min;
    int fd = open(sysdev, O_RDONLY);
    if (fd < 0)
        return;
    ssize_t len = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (len <= 0)
        return;
    buf[len] = 0;
    if (sscanf(buf, "%u:%u", &maj, &min) == 2)
        mknod(node, S_IFCHR | mode, makedev(maj, min));
}

static void make_dev(void)
{
    mount("tmpfs", "/dev", "tmpfs", MS_NOSUID, "mode=0755");
    mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));
    mknod("/dev/null", S_IFCHR | 0666, makedev(1, 3));
    mknod("/dev/zero", S_IFCHR | 0666, makedev(1, 5));
    mknod("/dev/random", S_IFCHR | 0666, makedev(1, 8));
    mknod("/dev/urandom", S_IFCHR | 0666, makedev(1, 9));
    mknod("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11));
    mknod_sys("/sys/class/pmsg/pmsg0/dev", "/dev/pmsg0", 0222);
}

/* kk.stage=N on the kernel command line: reboot after stage N (bisecting a
 * hang without a screen or serial console). Default: boot KitKat. */
static int stop_stage = 99;
/* kk.chain=1: at the stop stage exec the stock init (/init.stock) instead of
 * rebooting, so the phone comes back to stock Android with our log in dmesg. */
static int stop_chain;
static char **saved_argv;

static void read_cmdline(void)
{
    char *buf = cmdline;
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd < 0)
        return;
    ssize_t n = read(fd, buf, sizeof(cmdline) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = 0;
    buf[strcspn(buf, "\n")] = 0;
    char *p = strstr(buf, "kk.stage=");
    if (p)
        stop_stage = atoi(p + 9);
    if (strstr(buf, "kk.chain=1"))
        stop_chain = 1;
}

static void reboot_now(const char *why, const char *target)
{
    klog("rebooting: %s\n", why);
    sync();
    if (fork() == 0) {
        sleep(15);
        int fd = open("/proc/sysrq-trigger", O_WRONLY);
        klog("orderly reboot hung, sysrq-b (fd %d)\n", fd);
        if (fd >= 0)
            write(fd, "b", 1);
        _exit(1);
    }
    if (target)
        syscall(__NR_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, target);
    else
        reboot(RB_AUTOBOOT);
    klog("reboot() returned: %s\n", strerror(errno));
    for (;;)
        pause();
}

static void stage(int n, const char *what)
{
    klog("stage %d: %s\n", n, what);
    if (n >= stop_stage && stop_chain) {
        if (oops_fd >= 0) {
            char why[64];
            snprintf(why, sizeof(why), "chain test at stage %d", n);
            dump_log(why);
        } else {
            klog("no oops fd at stage %d\n", n);
        }
        klog("chaining to /init.stock\n");
        umount2("/sys", MNT_DETACH);
        umount2("/proc", MNT_DETACH);
        umount2("/dev", MNT_DETACH);
        if (kmsg >= 0)
            close(kmsg);
        if (pmsg >= 0)
            close(pmsg);
        saved_argv[0] = "/init";
        execv("/init.stock", saved_argv);
        for (;;)
            pause();
    }
    if (n >= stop_stage) {
        sleep(2);
        reboot_now("kk.stage reached", "bootloader");
    }
}

/* Persistent /data: the stock-unused opcust partition (400 MiB), formatted
 * once as ext4 with the label "kkdata". Mount it only if both the partition
 * name and the label match; otherwise fall back to RAM (tmpfs). */
static void mount_data(void)
{
    DIR *d = opendir("/sys/class/block");
    struct dirent *de;
    char dev[64] = "";
    while (d && (de = readdir(d))) {
        char path[256], line[128];
        snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        while (fgets(line, sizeof(line), f))
            if (!strcmp(line, "PARTNAME=opcust\n"))
                snprintf(dev, sizeof(dev), "/dev/block/%s", de->d_name);
        fclose(f);
        if (dev[0])
            break;
    }
    if (d)
        closedir(d);

    if (dev[0]) {
        unsigned char sb[1024];
        int fd = open(dev, O_RDONLY | O_CLOEXEC);
        int ok = fd >= 0 && pread(fd, sb, sizeof(sb), 1024) == sizeof(sb) &&
                 sb[0x38] == 0x53 && sb[0x39] == 0xef &&      /* ext4 magic */
                 !strncmp((char *)sb + 0x78, "kkdata", 16);  /* volume label */
        if (fd >= 0)
            close(fd);
        if (ok && mount(dev, "/data", "ext4", MS_NOSUID | MS_NODEV | MS_NOATIME, "") == 0) {
            klog("/data: %s (opcust, ext4 kkdata)\n", dev);
            return;
        }
        klog("/data: %s not usable (%s), using tmpfs\n", dev, ok ? strerror(errno) : "no kkdata ext4");
    } else {
        klog("/data: no opcust partition, using tmpfs\n");
    }
    mount("tmpfs", "/data", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0771,uid=1000,gid=1000");
}

/* /system from the unallocated tail of super (LP metadata of this phone:
 * the last partition ends at sector 15049952, super has 17825792 sectors;
 * nothing in the metadata, stock OTA snapshots included, refers to the
 * tail). The first 768 MiB of it hold an ext4 image labelled "kksystem";
 * it is mapped with a device-mapper linear target (read-write, so it can be
 * remounted rw for development) and mounted read-only over the ramdisk's
 * /system. Without a valid image, or with kk.system=ramdisk on the command
 * line, the ramdisk's own /system stays. */
#define KKSYS_START 15049952ULL
#define KKSYS_LEN   1572864ULL      /* 768 MiB */
#define SUPER_SECTORS 17825792ULL

static void dm_init_io(struct dm_ioctl *io, size_t size, const char *name)
{
    memset(io, 0, size);
    io->version[0] = 4;
    io->data_size = size;
    io->data_start = sizeof(*io);
    snprintf(io->name, sizeof(io->name), "%s", name);
}

static void mount_system(void)
{
    if (strstr(cmdline, "kk.system=ramdisk")) {
        klog("/system: ramdisk (kk.system=ramdisk)\n");
        return;
    }
    char super[64] = "";
    DIR *d = opendir("/sys/class/block");
    struct dirent *de;
    while (d && (de = readdir(d))) {
        char path[256], line[128];
        snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        while (fgets(line, sizeof(line), f))
            if (!strcmp(line, "PARTNAME=super\n"))
                snprintf(super, sizeof(super), "/dev/block/%s", de->d_name);
        fclose(f);
        if (super[0])
            break;
    }
    if (d)
        closedir(d);
    if (!super[0]) {
        klog("/system: no super partition, ramdisk\n");
        return;
    }
    /* sanity: super must be exactly the size the offsets were taken from */
    char sz[256];
    snprintf(sz, sizeof(sz), "/sys/class/block/%s/size", super + 11);
    FILE *f = fopen(sz, "r");
    unsigned long long sectors = 0;
    if (f) {
        if (fscanf(f, "%llu", &sectors) != 1)
            sectors = 0;
        fclose(f);
    }
    if (sectors != SUPER_SECTORS) {
        klog("/system: super has %llu sectors, expected %llu, ramdisk\n", sectors, SUPER_SECTORS);
        return;
    }

    int fd = open("/dev/device-mapper", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        mknod_sys("/sys/class/misc/device-mapper/dev", "/dev/device-mapper", S_IFCHR | 0600);
        fd = open("/dev/device-mapper", O_RDWR | O_CLOEXEC);
    }
    if (fd < 0) {
        klog("/system: no device-mapper (%s), ramdisk\n", strerror(errno));
        return;
    }
    char buf[4096];
    struct dm_ioctl *io = (struct dm_ioctl *)buf;
    dm_init_io(io, sizeof(buf), "kk_sys");
    if (ioctl(fd, DM_DEV_CREATE, io) < 0 && errno != EBUSY) {
        klog("/system: DM_DEV_CREATE: %s, ramdisk\n", strerror(errno));
        close(fd);
        return;
    }
    dm_init_io(io, sizeof(buf), "kk_sys");
    io->target_count = 1;
    struct dm_target_spec *t = (struct dm_target_spec *)(buf + sizeof(*io));
    t->sector_start = 0;
    t->length = KKSYS_LEN;
    snprintf(t->target_type, sizeof(t->target_type), "linear");
    char *params = (char *)(t + 1);
    snprintf(params, 128, "%s %llu", super, KKSYS_START);
    t->next = (sizeof(*t) + strlen(params) + 1 + 7) & ~7u;
    if (ioctl(fd, DM_TABLE_LOAD, io) < 0) {
        klog("/system: DM_TABLE_LOAD: %s, ramdisk\n", strerror(errno));
        close(fd);
        return;
    }
    dm_init_io(io, sizeof(buf), "kk_sys");
    if (ioctl(fd, DM_DEV_SUSPEND, io) < 0) {
        klog("/system: resume: %s, ramdisk\n", strerror(errno));
        close(fd);
        return;
    }
    close(fd);
    char node[64];
    snprintf(node, sizeof(node), "/dev/block/dm-%u", minor(io->dev));
    mknod(node, S_IFBLK | 0600, io->dev);

    unsigned char sb[1024];
    int bfd = open(node, O_RDONLY | O_CLOEXEC);
    int ok = bfd >= 0 && pread(bfd, sb, sizeof(sb), 1024) == sizeof(sb) &&
             sb[0x38] == 0x53 && sb[0x39] == 0xef &&
             !strncmp((char *)sb + 0x78, "kksystem", 16);
    if (bfd >= 0)
        close(bfd);
    if (!ok) {
        klog("/system: %s has no kksystem ext4, ramdisk\n", node);
        return;
    }
    if (mount(node, "/system", "ext4", MS_RDONLY | MS_NOATIME, "") < 0) {
        klog("/system: mount %s: %s, ramdisk\n", node, strerror(errno));
        return;
    }
    klog("/system: %s (super tail, ext4 kksystem)\n", node);
}

int main(int argc, char **argv)
{
    (void)argc;
    saved_argv = argv;
    umask(0);
    mkdir("/dev", 0755);
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    make_dev();

    kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    pmsg = open("/dev/pmsg0", O_WRONLY | O_CLOEXEC);
    read_cmdline();
    klog("KitKat shim starting (pmsg %s, stop after stage %d)\n",
         pmsg >= 0 ? "ok" : "missing", stop_stage);
    /* Qualcomm's restart path (download-mode cookie, reboot reason, PON
     * reboot mode) lives in modules; without them a restart may end in a
     * dead state. Load them before anything else. */
    read_deps();
    read_blocklist();
    load_with_deps("qcom-dload-mode.ko", 0);
    load_with_deps("qcom-reboot-reason.ko", 0);
    load_with_deps("reboot-mode.ko", 0);
    load_with_deps("qcom-pon.ko", 0);
    stage(0, "mounted, reboot modules loaded");

    /* Get the log channel up first: UFS (first-stage list), then
     * block2mtd + mtdoops on the oops partition, so a hang anywhere later
     * still leaves a kernel log behind after the reboot. */
    load_modules(MODDIR "/modules.load");
    wait_for("/sys/class/block/sda15", 10);
    make_block_nodes();
    /* What the log dump needs, opened while our /dev and /proc exist. */
    sysrq_fd = open("/proc/sysrq-trigger", O_WRONLY | O_CLOEXEC);
    oops_fd = open_oops("sda15");
    if (oops_fd >= 0)
        log_slot();
    stage(1, "first-stage modules, log dump ready");

    /* The recovery list is a superset that includes display and touch.
     * Already loaded modules return EEXIST. */
    load_modules(MODDIR "/modules.load.recovery");

    /* Stock vendor_dlkm modules the port carries (touch: diting's panel is
     * a Goodix GT9916 behind xiaomi_touch). Their other deps (msm_drm,
     * sched-walt, panel_event_notifier) are loaded by now. */
    load_ko("/kk/modules/xiaomi_touch.ko", "xiaomi_touch", "xiaomi_touch.ko");
    load_ko("/kk/modules/goodix_core.ko", "goodix_core", "goodix_core.ko");
    verbose = 0;
    stage(2, "recovery modules");

    mount_data();
    mount_system();
    stage(3, "about to exec /init.kk");

    /* Let KitKat's init build its own /dev, /proc and /sys. */
    umount2("/sys", MNT_DETACH);
    umount2("/proc", MNT_DETACH);
    umount2("/dev", MNT_DETACH);

    klog("starting /init.kk\n");
    pid_t kk = fork();
    if (kk == 0) {
        if (kmsg >= 0)
            close(kmsg);
        if (pmsg >= 0)
            close(pmsg);
        argv[0] = "/init";
        execv("/init.kk", argv);
        _exit(127);
    }
    supervise(kk);
    return 0;
}
