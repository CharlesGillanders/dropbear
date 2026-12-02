/* entropy_probe.c - v2, corrected LIB$GETJPI signature (6 args, no AST
 * params - that's only on the raw $GETJPIW system service, not this RTL
 * wrapper). Confirmed via the OpenVMS RTL Library manual, lib-228..232:
 *   LIB$GETJPI item-code [,process-id] [,process-name]
 *              [,resultant-value] [,resultant-string] [,resultant-length]
 * All by reference/descriptor; omitted optional args pass 0. */
#include <stdio.h>
#include <string.h>
#include <jpidef.h>

int LIB$GETJPI(long *item_code, unsigned int *pidadr, void *prcnam,
               void *resultant_value, void *resultant_string,
               unsigned short *resultant_length);
int SYS$GETTIM(void *timadr);

static void show_quad(const char *label, unsigned long q[2])
{
    printf("%-10s %08lX%08lX\n", label, q[1], q[0]);
}

static long getjpi_long(long item_code)
{
    long jc = item_code;
    long value = -1;
    int st = LIB$GETJPI(&jc, 0, 0, &value, 0, 0);
    printf("  GETJPI(%ld) status=%d value=%ld\n", item_code, st, value);
    return value;
}

int main(void)
{
    int i;
    unsigned long t1[2], t2[2];

    printf("Checking $GETTIM and the corrected LIB$GETJPI call...\n");

    for (i = 0; i < 5; i++) {
        int st = SYS$GETTIM(t1);
        printf("GETTIM[%d] status=%d ", i, st);
        show_quad("time", t1);
        getjpi_long(JPI$_CPUTIM);
    }

    printf("biocnt:    "); getjpi_long(JPI$_BIOCNT);
    printf("diocnt:    "); getjpi_long(JPI$_DIOCNT);
    printf("pagefaults:"); getjpi_long(JPI$_PAGEFLTS);
    printf("pid:       "); getjpi_long(JPI$_PID);

    SYS$GETTIM(t1);
    SYS$GETTIM(t2);
    show_quad("t1", t1); show_quad("t2", t2);
    printf("delta low word (back-to-back calls) = %lu\n", t2[0] - t1[0]);

    printf("RESULT ok\n");
    return 1;
}
