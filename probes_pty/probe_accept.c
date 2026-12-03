/* probe_accept.c - does a socket THIS process accept() itself (not
 * inherited from UCX's auxiliary server) support select()/fcntl()/
 * getsockname() normally? If so, the real fix for section 19/20's
 * blocker is for Dropbear to listen itself (NON_INETD_MODE) rather than
 * rely on the auxiliary server's handoff at all.
 *
 * Run standalone (not through the UCX service) on a fixed test port.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>

int main()
{
	FILE *log = fopen("DUA1:[DB.ETC]PROBE_ACCEPT.LOG", "w");
	int lfd, cfd, rc, fl;
	struct sockaddr_in addr;
	int addrlen;

	if (!log) {
		return 1;
	}

	lfd = socket(AF_INET, SOCK_STREAM, 0);
	fprintf(log, "socket(): lfd=%d errno=%d\n", lfd, errno);
	fflush(log);

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = 0;
	addr.sin_port = htons(22);
	rc = bind(lfd, (struct sockaddr *)&addr, sizeof(addr));
	fprintf(log, "bind(:2345): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	fflush(log);

	rc = listen(lfd, 1);
	fprintf(log, "listen(): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
	fflush(log);

	{
		/* Match dropbear's exact call: struct sockaddr_storage (128
		 * bytes, fake-rfc2553.h) and socklen_t, not sockaddr_in/int -
		 * does accept() reject an addrlen this much bigger than
		 * sizeof(sockaddr_in)? PORTING.md section 20. */
		char big[128];
		int biglen = sizeof(big);
		memset(big, 0, sizeof(big));
		cfd = accept(lfd, (struct sockaddr *)big, &biglen);
		fprintf(log, "accept() [128-byte addrlen]: cfd=%d errno=%d (%s) biglen_after=%d\n",
		        cfd, errno, strerror(errno), biglen);
		fflush(log);
	}

	if (cfd >= 0) {
		addrlen = sizeof(addr);
		errno = 0;
		rc = getsockname(cfd, (struct sockaddr *)&addr, &addrlen);
		fprintf(log, "getsockname(cfd): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
		fflush(log);

		errno = 0;
		fl = fcntl(cfd, F_GETFL, 0);
		fprintf(log, "fcntl(cfd, F_GETFL): fl=%d errno=%d (%s)\n", fl, errno, strerror(errno));
		fflush(log);

		{
			fd_set readfds;
			struct timeval tv;
			FD_ZERO(&readfds);
			FD_SET(cfd, &readfds);
			tv.tv_sec = 3;
			tv.tv_usec = 0;
			errno = 0;
			rc = select(cfd + 1, &readfds, NULL, NULL, &tv);
			fprintf(log, "select(cfd readable, 3s): rc=%d errno=%d (%s)\n", rc, errno, strerror(errno));
			fflush(log);
		}

		rc = write(cfd, "accept-hello\r\n", 14);
		fprintf(log, "write(cfd): rc=%d errno=%d\n", rc, errno);
		fflush(log);
	}

	fclose(log);
	return 0;
}
