/* tryopen.c - try to open the same file O_RDWR right now, report exactly
 * what happens (no retry loop - this is to observe the raw behaviour). */
#include <stdio.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>

int main(void)
{
    int fd = open("RTEST_SEED.DAT", O_RDWR);
    if (fd < 0) {
        printf("tryopen: DENIED, errno=%d (%s)\n", errno, strerror(errno));
        return 1;  /* this is the expected/good outcome for our design */
    }
    printf("tryopen: SUCCEEDED (fd=%d) -- open() did NOT deny concurrent access!\n", fd);
    close(fd);
    return 1;
}
