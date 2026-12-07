/* memgrab PID OUTPREFIX: dump every shared mapping of PID that is at least
 * 8 MB (gralloc/DRM framebuffers) to OUTPREFIX-<n>.raw via /proc/PID/mem. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: memgrab PID PREFIX\n"); return 2; }
    char path[64], line[512];
    snprintf(path, sizeof(path), "/proc/%s/maps", argv[1]);
    FILE *maps = fopen(path, "r");
    snprintf(path, sizeof(path), "/proc/%s/mem", argv[1]);
    int mem = open(path, O_RDONLY);
    if (!maps || mem < 0) { perror("open"); return 1; }
    int n = 0;
    while (fgets(line, sizeof(line), maps)) {
        uint64_t s, e; char perms[8];
        if (sscanf(line, "%" SCNx64 "-%" SCNx64 " %7s", &s, &e, perms) != 3) continue;
        if (e - s < 8 * 1024 * 1024 || perms[3] != 's') continue;
        char out[256];
        snprintf(out, sizeof(out), "%s-%d.raw", argv[2], n++);
        FILE *o = fopen(out, "w");
        size_t len = e - s;
        char *buf = malloc(len);
        ssize_t r = pread64(mem, buf, len, s);
        if (r > 0) fwrite(buf, 1, r, o);
        fclose(o);
        free(buf);
        line[strcspn(line, "\n")] = 0;
        printf("%s %zd bytes <- %s\n", out, r, line);
    }
    return 0;
}
