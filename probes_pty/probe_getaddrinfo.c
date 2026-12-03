/* probe_getaddrinfo.c - does getaddrinfo(NULL, "22", AI_PASSIVE, ...) work
 * on this VAX's TCP/IP stack, the way dropbear_listen() (netio.c) needs it
 * to for NON_INETD_MODE's listen() setup? Run standalone.
 */
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <errno.h>
#include <string.h>

int main()
{
	FILE *log = fopen("DUA1:[DB.ETC]PROBE_GAI.LOG", "w");
	struct addrinfo hints, *res, *r;
	int err, n;

	if (!log) {
		return 1;
	}

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_PASSIVE;

	errno = 0;
	err = getaddrinfo(NULL, "22", &hints, &res);
	fprintf(log, "getaddrinfo(NULL, \"22\"): err=%d errno=%d (%s)\n", err, errno, strerror(errno));
	fflush(log);

	errno = 0;
	hints.ai_flags = 0;
	err = getaddrinfo("127.0.0.1", "22", &hints, &res);
	fprintf(log, "getaddrinfo(127.0.0.1, \"22\"): err=%d errno=%d (%s)\n", err, errno, strerror(errno));
	fflush(log);

	errno = 0;
	hints.ai_flags = AI_PASSIVE;
	err = getaddrinfo("0.0.0.0", "22", &hints, &res);
	fprintf(log, "getaddrinfo(0.0.0.0, \"22\"): err=%d errno=%d (%s)\n", err, errno, strerror(errno));
	fflush(log);

	if (err != 0) {
		fclose(log);
		return 1;
	}

	n = 0;
	for (r = res; r; r = r->ai_next) {
		struct sockaddr_in *sin = (struct sockaddr_in *)r->ai_addr;
		fprintf(log, "result %d: family=%d addrlen=%d port=%d addr=%08lx\n",
		        n, r->ai_family, r->ai_addrlen,
		        (int)ntohs(sin->sin_port), (unsigned long)sin->sin_addr.s_addr);
		fflush(log);
		n++;
	}

	fclose(log);
	return 0;
}
