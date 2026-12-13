/* vta_probe1.c - PORTING.md section 47. Standalone, minimal: tests whether
 * SYS$ASSIGN("VTA0:") clones a new VTAn: unit the way PTD$CREATE clones a
 * new FTAn: unit from the pty template - a claim from an external guide
 * Charles shared, not yet verified against this VAX. Just assigns and
 * prints back the real device name via SYS$GETDVIW - no process creation,
 * no writes, nothing destructive. */
#include <stdio.h>
#include <string.h>
#include <descrip.h>
#include <ssdef.h>

#define MY_DVI_DEVNAM 32
#define DVI$_DEVCLASS 4
#define DVI$_DEVTYPE 6
#define DVI$_DEVDEPEND 10
#define DVI$_DEVDEPEND2 28
#define DEV$M_RTT 0x4
struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };

int SYS$ASSIGN(void *devnam, unsigned short *chan, unsigned long acmode,
               void *mbxnam, unsigned long flags);
int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam,
                void *itmlst, void *iosb, void *astadr, unsigned long astprm,
                void *nullarg);
int SYS$DASSGN(unsigned short chan);

int main(void)
{
    static $DESCRIPTOR(vta_dsc, "VTA0:");
    unsigned short chan = 0;
    int status;
    char devnam[65];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[1];

    status = SYS$ASSIGN(&vta_dsc, &chan, 0, 0, 0);
    printf("SYS$ASSIGN(\"VTA0:\") status=%%X%08lX chan=%u\n", (unsigned long)status, chan);
    if (!(status & 1)) return 0x10000002;

    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = sizeof(devnam) - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devnam;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, chan, 0, item_list, 0, 0, 0, 0);
    devnam[devnam_len < sizeof(devnam) - 1 ? devnam_len : sizeof(devnam) - 1] = '\0';
    printf("SYS$GETDVIW status=%%X%08lX cloned devnam='%s'\n", (unsigned long)status, devnam);

    {
        unsigned long raw_class = 0, raw_type = 0, raw_devdepend = 0, raw_devdepend2 = 0;
        struct getdvi_item dvi_items[4];

        memset(dvi_items, 0, sizeof(dvi_items));
        dvi_items[0].buflen = 4; dvi_items[0].itmcod = DVI$_DEVCLASS; dvi_items[0].bufaddr = &raw_class;
        dvi_items[1].buflen = 4; dvi_items[1].itmcod = DVI$_DEVTYPE; dvi_items[1].bufaddr = &raw_type;
        dvi_items[2].buflen = 4; dvi_items[2].itmcod = DVI$_DEVDEPEND; dvi_items[2].bufaddr = &raw_devdepend;
        dvi_items[3].buflen = 4; dvi_items[3].itmcod = DVI$_DEVDEPEND2; dvi_items[3].bufaddr = &raw_devdepend2;
        status = SYS$GETDVIW(0, chan, 0, dvi_items, 0, 0, 0, 0);
        printf("GETDVIW(characteristics) status=%%X%08lX class=%%X%08lX type=%%X%08lX devdepend=%%X%08lX devdepend2=%%X%08lX\n",
               (unsigned long)status, raw_class, raw_type, raw_devdepend, raw_devdepend2);
        printf("DEV$M_RTT (%%X04) is %s in devdepend\n",
               (raw_devdepend & DEV$M_RTT) ? "SET" : "CLEAR");
    }

    /* Deliberately leave the channel assigned (don't DASSGN) so the cloned
       unit, if any, is still visible to SHOW DEVICE VTA afterward. */
    return 1;
}
