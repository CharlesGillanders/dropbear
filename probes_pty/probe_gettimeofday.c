/* probe_gettimeofday.c - does gettimeofday() work and actually advance
 * between calls? dbutil.c's gettime_wrapper() falls back to it on VMS
 * (no clock_gettime()); if it returns garbage/constant values,
 * common-session.c's select_timeout() could compute a bogus (e.g. zero
 * or negative, clamped) timeout every loop pass - a tight busy-loop
 * matching the CPU/IO pattern seen running the NON_INETD_MODE listener
 * (PORTING.md section 20).
 */
#include <stdio.h>
#include <sys/time.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

int main()
{
	FILE *log = fopen("DUA1:[DB.ETC]PROBE_GTOD.LOG", "w");
	struct timeval tv;
	int i, rc;

	if (!log) {
		return 1;
	}

	for (i = 0; i < 5; i++) {
		errno = 0;
		rc = gettimeofday(&tv, NULL);
		fprintf(log, "gettimeofday() #%d: rc=%d errno=%d (%s) tv_sec=%ld tv_usec=%ld\n",
		        i, rc, errno, strerror(errno), (long)tv.tv_sec, (long)tv.tv_usec);
		fflush(log);
		sleep(1);
	}

	fclose(log);
	return 0;
}
