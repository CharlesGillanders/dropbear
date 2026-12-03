/* probe_listen_select.c - does select() on a LISTENING socket (before any
 * accept()) correctly report "not readable" when no connection is
 * pending, or does it falsely report ready, causing accept() to fail and
 * the caller to spin? (svr-main.c's NON_INETD_MODE accept loop busy-loops
 * after being woken once - PORTING.md section 20.) Run standalone.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#define TCP_NODELAY 1

int main()
{
	FILE *log = fopen("DUA1:[DB.ETC]PROBE_LSEL.LOG", "w");
	int lfd, rc, i;
	struct sockaddr_in addr;

	if (!log) {
		return 1;
	}

	lfd = socket(AF_INET, SOCK_STREAM, 0);

	{
		int val = 1;
		rc = setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (void*)&val, sizeof(val));
		fprintf(log, "setsockopt SO_REUSEADDR: rc=%d errno=%d\n", rc, errno);
		rc = setsockopt(lfd, IPPROTO_TCP, TCP_NODELAY, (void*)&val, sizeof(val));
		fprintf(log, "setsockopt TCP_NODELAY: rc=%d errno=%d\n", rc, errno);
		fflush(log);
	}

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(2346);
	rc = bind(lfd, (struct sockaddr *)&addr, sizeof(addr));
	fprintf(log, "bind: rc=%d errno=%d\n", rc, errno);
	rc = listen(lfd, 1);
	fprintf(log, "listen: rc=%d errno=%d\n", rc, errno);
	fflush(log);

	for (i = 0; i < 5; i++) {
		fd_set readfds;
		FD_ZERO(&readfds);
		FD_SET(lfd, &readfds);
		errno = 0;
		rc = select(lfd + 1, &readfds, NULL, NULL, NULL);
		fprintf(log, "select #%d (NULL timeout, no pending conn): rc=%d errno=%d isset=%d\n",
		        i, rc, errno, FD_ISSET(lfd, &readfds) ? 1 : 0);
		fflush(log);
		if (i == 0 && rc > 0) {
			break; /* would otherwise spin forever if this reproduces the bug */
		}
	}

	fclose(log);
	return 0;
}
