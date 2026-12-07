/* zerochk DEV: report which 1 MiB chunks of a block device are not all zero. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    static unsigned char buf[1 << 20];
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror(argv[1]); return 1; }
    long n = 0, nz = 0;
    ssize_t r;
    while ((r = read(fd, buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < r; i++)
            if (buf[i]) { if (nz < 20) printf("non-zero MiB %ld at +%zd\n", n, i); nz++; break; }
        n++;
    }
    printf("%s: %ld MiB read, %ld non-zero\n", argv[1], n, nz);
    return 0;
}
