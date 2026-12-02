/* holder.c - open a file exclusively (plain open(), no SHR= tricks), hold it
 * open for a few seconds, then release. Run via SPAWN/NOWAIT so tryopen.c
 * can attempt to open the SAME file while this is still holding it, to see
 * DEC C/RMS's actual default sharing behaviour (not assumed). */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

int main(void)
{
    int fd = open("RTEST_SEED.DAT", O_RDWR | O_CREAT, 0600);
    if (fd < 0) {
        printf("holder: open failed, errno=%d (%s)\n", errno, strerror(errno));
        return 0x10000002;
    }
    printf("holder: opened fd=%d, holding for 10 seconds (longer than vms_random.c's retry budget)...\n", fd);
    fflush(stdout);
    sleep(10);
    close(fd);
    printf("holder: released\n");
    return 1;
}
