/*
 * kkdm: create a read-only device-mapper "linear" device (KitKat has no
 * dmsetup). Used to map stock logical partitions out of super without
 * touching super:
 *
 *   kkdm NAME BLOCKDEV START_SECTOR NUM_SECTORS [rw]   -> prints dm-N
 *
 * The table is loaded with DM_READONLY_FLAG, so the mapped device refuses
 * writes, unless "rw" is given (only for the port's own space, such as the
 * free tail of super that holds the system image).
 *
 * Build: aarch64-linux-android24-clang -O2 -static -o kkdm kkdm.c
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <linux/dm-ioctl.h>

static void init_io(struct dm_ioctl *io, size_t size, const char *name)
{
    memset(io, 0, size);
    io->version[0] = 4;
    io->version[1] = 0;
    io->version[2] = 0;
    io->data_size = size;
    io->data_start = sizeof(*io);
    snprintf(io->name, sizeof(io->name), "%s", name);
}

int main(int argc, char **argv)
{
    int rw = argc == 6 && !strcmp(argv[5], "rw");
    if (argc != 5 && !rw) {
        fprintf(stderr, "usage: kkdm NAME BLOCKDEV START_SECTOR NUM_SECTORS [rw]\n");
        return 2;
    }
    const char *name = argv[1], *blk = argv[2];
    unsigned long long start = strtoull(argv[3], NULL, 0);
    unsigned long long len = strtoull(argv[4], NULL, 0);

    int fd = open("/dev/device-mapper", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("/dev/device-mapper");
        return 1;
    }

    char buf[4096];
    struct dm_ioctl *io = (struct dm_ioctl *)buf;

    init_io(io, sizeof(buf), name);
    if (ioctl(fd, DM_DEV_CREATE, io) < 0 && errno != EBUSY) {
        perror("DM_DEV_CREATE");
        return 1;
    }

    init_io(io, sizeof(buf), name);
    io->flags = rw ? 0 : DM_READONLY_FLAG;
    io->target_count = 1;
    struct dm_target_spec *t = (struct dm_target_spec *)(buf + sizeof(*io));
    t->sector_start = 0;
    t->length = len;
    snprintf(t->target_type, sizeof(t->target_type), "linear");
    char *params = (char *)(t + 1);
    snprintf(params, sizeof(buf) - sizeof(*io) - sizeof(*t), "%s %llu", blk, start);
    size_t plen = strlen(params) + 1;
    t->next = (sizeof(*t) + plen + 7) & ~7u;
    if (ioctl(fd, DM_TABLE_LOAD, io) < 0) {
        perror("DM_TABLE_LOAD");
        return 1;
    }

    init_io(io, sizeof(buf), name);
    if (ioctl(fd, DM_DEV_SUSPEND, io) < 0) { /* no SUSPEND flag: resume */
        perror("DM_DEV_SUSPEND(resume)");
        return 1;
    }
    printf("dm-%u %u:%u\n", minor(io->dev), major(io->dev), minor(io->dev));
    return 0;
}
