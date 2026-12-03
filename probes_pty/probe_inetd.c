/* probe_inetd.c - diagnose what UCX's auxiliary-server-inherited fd 0/1
 * actually support, when a service is spawned for a real inbound TCP
 * connection. See vms/PORTING.md section 19.
 *
 * Swapped in temporarily in place of DROPBEAR.EXE in the DROPBEAR_SSH
 * UCX service's run procedure, then connected to from the host.
 */
#include <stdio.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/time.h>

int main()
{
	FILE *log = fopen("DUA1:[DB.ETC]PROBE_INETD.LOG", "w");
	struct sockaddr_in addr;
	int addrlen;
	int rc, fl, one;
	char buf[16];

	if (!log) {
		return 1;
	}

	addrlen = sizeof(addr);
	errno = 0;
	rc = getsockname(0, (struct sockaddr *)&addr, &addrlen);
	fprintf(log, "getsockname(0): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	fflush(log);

	errno = 0;
	fl = fcntl(0, F_GETFL, 0);
	fprintf(log, "fcntl(0, F_GETFL): fl=%d errno=%d (%s)\n", fl, errno, strerror(errno));
	fflush(log);

	errno = 0;
	one = 1;
	rc = ioctl(0, FIONBIO, &one);
	fprintf(log, "ioctl(0, FIONBIO, 1): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	fflush(log);

	errno = 0;
	rc = write(1, "probe-hello\r\n", 13);
	fprintf(log, "write(1, \"probe-hello\"): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	fflush(log);

	{
		fd_set readfds;
		struct timeval tv;
		FD_ZERO(&readfds);
		FD_SET(0, &readfds);
		tv.tv_sec = 3;
		tv.tv_usec = 0;
		errno = 0;
		rc = select(1, &readfds, NULL, NULL, &tv);
		fprintf(log, "select(fd 0 readable, 3s): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
		fflush(log);
	}

	errno = 0;
	rc = read(0, buf, sizeof(buf));
	fprintf(log, "read(0): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	fflush(log);

	fclose(log);
	return 0;
}
