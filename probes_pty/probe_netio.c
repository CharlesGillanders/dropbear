/* probe_netio.c - is there a REAL UCX socket descriptor at some fd other
 * than 0/1 that getsockname()/select() DO work on? (fd 0/1 fail both,
 * section 19/20 - maybe they're just CRTL aliases for inheritance and the
 * underlying UCX socket lives elsewhere.)
 *
 * Swapped in temporarily in place of DROPBEAR.EXE in the DROPBEAR_SSH
 * UCX service's run procedure, then restored.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>

int main()
{
	FILE *log = fopen("DUA1:[DB.ETC]PROBE_NETIO.LOG", "w");
	struct sockaddr_in addr;
	int addrlen;
	int fd, rc;

	if (!log) {
		return 1;
	}

	for (fd = 0; fd < 32; fd++) {
		addrlen = sizeof(addr);
		errno = 0;
		rc = getsockname(fd, (struct sockaddr *)&addr, &addrlen);
		fprintf(log, "fd %d: getsockname rc=%d errno=%d (%s)\n",
		        fd, rc, errno, strerror(errno));
		fflush(log);
	}

	fprintf(log, "scan done\n");
	fclose(log);
	return 0;
}
