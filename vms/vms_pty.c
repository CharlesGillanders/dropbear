/* vms_pty.c - implementation of the VMS pty/process backend declared in
 * vms_pty.h. Generalizes probes_pty/pty_probe3.c's proven single-shot
 * mechanism (PTD$CREATE/SYS$CREPRC/async PTD$READ+WRITE with AST chaining/
 * self-pipe select() trick) into a reusable, multi-instance API for
 * svr-chansession.c and common-channel.c. See PORTING.md sections 13-17.
 *
 * Two differences from the probes, both needed for real session traffic
 * rather than a fixed test script:
 *
 *  - A ring buffer decouples "data arrived via an AST" from "the event loop
 *    got around to reading it", since real sessions don't read every chunk
 *    immediately. The next PTD$READ is only re-queued once there's room for
 *    another chunk, giving real backpressure instead of silently dropping
 *    data if the ring ever filled (it's sized generously relative to one
 *    read chunk, so this is a safety net, not the common case).
 *  - Writes track a single "in flight" PTD$WRITE with a completion AST
 *    (the probes used astadr=0, fire-and-forget, fine for one scripted
 *    write; real sessions need to know when it's safe to reuse the write
 *    buffer). A write attempted while one is already in flight returns 0
 *    (nothing accepted) rather than corrupting the in-flight buffer; the
 *    caller's data stays queued and retries next event-loop pass.
 */
#include "includes.h"
#include "dbutil.h"
#include "dbmalloc.h"
#include "vms_pty.h"

#ifdef __VMS

#include <types.h>
#include <socket.h>
#include <in.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

#define MY_DVI_DEVNAM 32   /* DVI$_DEVNAM - PORTING.md section 14 */

/* PORTING.md section 38: PTD$CREATE's characteristics block. Hardcoded
 * from a real FTA0: device's own DVI$_DEVTYPE/DEVCLASS/DEVDEPEND/
 * DEVDEPEND2 (captured via probes_pty/pty_probe6.c, byte-verified against
 * what actually got passed to PTD$CREATE) rather than queried live here:
 * this server runs detached, with no real controlling terminal of its
 * own to query sensibly. Passing 0,0 instead (what this port did before)
 * creates a pty with class=type=width=page=0 - not a valid terminal
 * class at all, confirmed to force uppercase-only echo (TT$M_LOWER off)
 * and implicated (though not proven solely responsible - see section 38's
 * "Still open") in the final post-login DCL stall. */
struct vms_tt_chars {
    unsigned char tt_class, tt_type;
    short tt_page_width;
    unsigned char tt_characteristics[3];
    unsigned char tt_length;
    int tt_extended;
};

int PTD$CREATE(unsigned short *chan, unsigned long acmode, void *charbuff,
               unsigned short bufflen, void *astadr, unsigned long astprm,
               unsigned long ast_acmode, void *inadr);
int PTD$READ(unsigned long efn, unsigned short chan, void *astadr,
             unsigned long astprm, void *readbuf, unsigned short readbuf_len);
int PTD$WRITE(unsigned short chan, void *astadr, unsigned long astprm,
              void *wrtbuf, unsigned short wrtbuf_len, void *echobuf,
              unsigned short echobuf_len);
int PTD$DELETE(unsigned short chan);
int SYS$SETAST(unsigned long enbflg);
int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam,
                void *itmlst, void *iosb, void *astadr, unsigned long astprm,
                void *nullarg);
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);
int SYS$GETUAI(unsigned long efn, void *contxt, void *usrnam, void *itmlst,
               void *iosb, void *astadr, unsigned long astprm);
int SYS$HASH_PASSWORD(void *pwd, unsigned char alg, unsigned short salt,
                       void *usrnam, void *hash);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

/* PORTING.md sections 40-42: real LOGINOUT.EXE authentication, under
 * PRC$M_INTER, never delivers its own "$" prompt to this pty once DCL
 * takes over (confirmed root cause - every flag combination that makes
 * LOGINOUT show a real Username:/Password: dialog hits this; every
 * combination that avoids it skips real authentication too). The fix:
 * this port now does the authentication itself (the same technique
 * LOGINOUT uses internally, documented and VAX-compatible - confirmed by
 * a link test; VMS's newer $ACM/$ACMW facility that LOGINOUT uses on
 * modern OpenVMS was confirmed NOT to exist on this VAX the same way),
 * then runs DCL.EXE directly - proven clean over this exact pty in
 * section 40. The UAI$_ and PQL$_ item code values below are from this
 * VAX's own GNU_CC:[000000.INCLUDE.VMS]UAIDEF.H/PQLDEF.H, not guessed. */
#define UAI$_UIC         6
#define UAI$_DEFDEV      13
#define UAI$_DEFDIR      14
#define UAI$_PWD         18
#define UAI$_LOGFAILS    20
#define UAI$_SALT        21
#define UAI$_ENCRYPT     22
#define UAI$_PRI         47
#define UAI$_PRIV        31
#define UAI$_FLAGS       35
#define UAI$_BIOLM       53
#define UAI$_DIOLM       54
#define UAI$_TQCNT       55
#define UAI$_ASTLM       56
#define UAI$_ENQLM       57
#define UAI$_FILLM       58
#define UAI$_WSQUOTA     60
#define UAI$_DFWSCNT     61
#define UAI$_WSEXTENT    62
#define UAI$_PGFLQUOTA   63
#define UAI$_BYTLM       65
#define UAI$_JTQUOTA     67
#define UAI$M_DISACNT    0x10   /* bit in UAI$_FLAGS - AUTHORIZE's DISUSER */

#define PQL$_LISTEND     0
#define PQL$_ASTLM       1
#define PQL$_BIOLM       2
#define PQL$_BYTLM       3
#define PQL$_DIOLM       5
#define PQL$_FILLM       6
#define PQL$_PGFLQUOTA   7
#define PQL$_TQELM       9
#define PQL$_WSQUOTA     10
#define PQL$_WSDEFAULT   11
#define PQL$_ENQLM       12
#define PQL$_WSEXTENT    13
#define PQL$_JTQUOTA     14

/* Maximum failed login attempts before disconnecting - matches the
   spirit of VMS's own LGI_BRK_LIM, though break-in evasion bookkeeping
   itself (SYS$SCAN_INTRUSION) isn't wired up yet - see PORTING.md
   section 42 "Still open". */
#define VMS_LOGIN_MAX_ATTEMPTS 3
#define VMS_LOGIN_LINE_MAX 32

#define PAGE_SIZE 512
/* The aligned region is split into three equal-sized staging buffers: the
 * PTD$READ target, the PTD$WRITE source, and (PORTING.md section 31) a
 * PTD$WRITE echo buffer - DEC's own SYS$EXAMPLES:LOGGER.C always supplies
 * one for this exact access pattern (feeding a pty a few bytes at a time),
 * not as an optimization but because without it, per the OpenVMS I/O User's
 * Reference Manual (section 30), immediately-echoed characters fall back to
 * whatever PTD$READ happens to be pending instead of riding the write's own
 * completion - same split shape as pty_probe2/3.c's original read/write
 * halves, just three now instead of two. */
#define PAGES_PER_REGION 2
#define IOBUF_PAGES (PAGES_PER_REGION * 3)
#define STAGE_LEN (PAGES_PER_REGION * PAGE_SIZE - 4)

/* PORTING.md section 37: every PTD$WRITE into this pty loses its first
 * WRITE_PAD_LEN bytes - confirmed directly via PTD$READ's own io->count,
 * not an indexing bug in this file. vms_pty_write() prepends this many
 * disposable bytes to every write to absorb the loss. */
#define WRITE_PAD_LEN 4

/* Generous relative to one STAGE_LEN chunk, so the ring only fills up if the
 * event loop falls well behind - a safety net against lost data, not the
 * expected case. */
#define RING_SIZE 8192

struct VmsPty {
    unsigned short chan;
    char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];
    char *read_stage;   /* PTD$READ target, inside the registered inadr range */
    char *write_stage;  /* PTD$WRITE source, also inside inadr */
    char *echo_stage;   /* PTD$WRITE echo-buffer target, also inside inadr */

    /* Read side: AST-filled ring buffer, drained by vms_pty_read(). ring_count
     * is mutated by BOTH vms_pty_read_ast() (++) and vms_pty_read() (--) - a
     * VMS AST is delivered inline on the mainline's own stack and can land
     * mid-instruction in the middle of a non-atomic read-modify-write, so
     * every mainline touch of ring_head/ring_count is bracketed with
     * SYS$SETAST(0)/(1) below (the AST side needs no such bracket - ASTs for
     * one process are delivered serially, never nested, so it can't race
     * against itself). Found by inspection while investigating the section
     * 27/28 real-login hang (PORTING.md section 29) - a genuine latent race
     * regardless, though it turned out NOT to be that hang's actual cause
     * (section 29 measured identical behavior before and after this fix). */
    unsigned char ring[RING_SIZE];
    unsigned ring_head, ring_tail, ring_count;
    int read_paused;   /* true if the ring was too full to re-queue PTD$READ;
                           vms_pty_read() re-queues once there's room again */
    int eof;           /* PTD$READ's AST saw an I/O error - pty/LOGINOUT gone */

    /* Write side: at most one PTD$WRITE in flight. */
    int write_busy;

    int pipe_rd, pipe_wr;  /* loopback TCP socket pair standing in for a
                               Unix self-pipe (no socketpair()/AF_UNIX here) */

    unsigned long pid;     /* DCL's pid, informational only for now -
                               see PORTING.md on exit-status simplifications */

    /* PORTING.md sections 40-42: pre-login credential capture, replacing
       LOGINOUT.EXE's own broken-over-this-pty interactive dialog. Before
       logged_in, this pty's real PTD$ channel isn't attached to anything
       yet (no process spawned) - vms_pty_read()/vms_pty_write() work
       against synth_out/the line-collection state below instead of real
       PTD$READ/PTD$WRITE. */
    int logged_in;
    int collecting_password;
    int login_attempts;
    char line_buf[VMS_LOGIN_LINE_MAX + 1];
    unsigned line_len;
    char pending_username[33];
    char synth_out[1024];
    unsigned synth_head, synth_len;

    /* PORTING.md section 42 (post-login setup): DCL.EXE run directly
       defaults to SYS$SYSROOT:[SYSMGR], not the account's real home
       directory (no LOGINOUT ever runs to do that lookup). setup_stage
       drives a short, hidden-from-the-user exchange right after DCL's
       first "$" prompt, auto-injecting "SET DEFAULT" before real
       passthrough begins: 0 = none pending, 1 = waiting for DCL's first
       "$" so the SET DEFAULT can be sent, 2 = sent, waiting for the
       resulting "$" before exposing the session for real. */
    int setup_stage;
    char home_dir[80];
    char setup_last2[2];
};

/* Appends to the pre-login synthetic output buffer (prompts, echoed
   username characters, failure messages) that vms_pty_read() drains
   before the real pty is attached to anything. Silently truncates on
   overflow - every caller only ever appends a short, fixed message, so
   this is a safety net, not an expected path. */
static void synth_append(VmsPty *pty, const char *s, unsigned len)
{
    unsigned i;
    for (i = 0; i < len && pty->synth_len < sizeof(pty->synth_out); i++) {
        pty->synth_out[(pty->synth_head + pty->synth_len) % sizeof(pty->synth_out)] = s[i];
        pty->synth_len++;
    }
}

static void synth_append_str(VmsPty *pty, const char *s)
{
    synth_append(pty, s, (unsigned)strlen(s));
}

static void vms_pty_read_ast(unsigned long astprm);
static void vms_pty_write_ast(unsigned long astprm);
static int vms_pty_write_running(VmsPty *pty, const void *buf, unsigned len);

static void signal_pipe(VmsPty *pty)
{
    char b = 'X';
    /* A connected loopback TCP socket write of one byte doesn't block;
       errors here just mean the pipe is already torn down (teardown race),
       nothing more to do. */
    write(pty->pipe_wr, &b, 1);
}

static void queue_read(VmsPty *pty)
{
    int status = PTD$READ(0, pty->chan, vms_pty_read_ast, (unsigned long)pty,
                           pty->read_stage, (unsigned short)STAGE_LEN);
    if (!(status & 1)) {
        pty->eof = 1;
        signal_pipe(pty);
    } else {
        pty->read_paused = 0;
    }
}

/* AST completion for PTD$READ. Appends the chunk to the ring buffer, wakes
 * the event loop via the self-pipe, and re-queues the next read - unless
 * the ring doesn't have room for another full chunk, in which case
 * vms_pty_read() re-queues it once the caller has drained some data. */
static void vms_pty_read_ast(unsigned long astprm)
{
    VmsPty *pty = (VmsPty *)astprm;
    struct iosb *io = (struct iosb *)pty->read_stage;
    int datalen = io->count;
    char *data = pty->read_stage + 4;
    int i;

    if (!(io->status & 1)) {
        /* LOGINOUT exited / pty torn down - same meaning as a Unix pty
           master read() returning 0. */
        pty->eof = 1;
        signal_pipe(pty);
        return;
    }

    if (datalen < 0) datalen = 0;
    if (datalen > STAGE_LEN) datalen = STAGE_LEN;

    /* PORTING.md section 42: right after DCL's very first "$" prompt,
       inject a "SET DEFAULT" to the account's real home directory, so the
       session doesn't start in SYS$SYSROOT:[SYSMGR] (what DCL.EXE
       defaults to on its own, with no LOGINOUT ever running to look that
       up). An earlier version of this tried to hide the exchange from the
       real user by suppressing ring-buffer output until a second "$"
       confirmed it had completed - dropped after testing showed a real
       race: the client types its own next command the moment it sees the
       exposed prompt, which can land on the wire before this port's own
       "$" detection (a trailing-2-byte heuristic, since a real PTD$READ
       can split or batch output arbitrarily) has resolved, interleaving
       the two on DCL's single input stream. Letting the command be
       visible - one extra, harmless "$ SET DEFAULT ..." line during
       login - needs no suppression and so has no race to get wrong.
       A second, subtler bug (also found by testing): issuing the actual
       PTD$WRITE for this command from here, inside the PTD$READ
       completion AST itself, corrupted later unrelated writes - a 4-byte
       slice of this command's own text (not the write-pad bytes) would
       resurface stuck to the front of a later, otherwise unrelated
       command's echo. Removing just this one write and keeping
       everything else (rapid consecutive real client writes, no AST
       involved) proved perfectly clean, isolating it to writing from
       AST context specifically. Deferred: this only marks the command
       pending (setup_stage 2); vms_pty_read(), the public/mainline
       dispatcher, performs the real write once control returns there.
       A third attempt - waiting for the resulting second "$" (proof the
       driver's echo had actually settled, not just that PTD$WRITE's
       queueing call had returned) before letting the client write again
       - was tried and dropped: it turned a cosmetic artifact into a
       real hang when that second "$" wasn't recognized, which is worse.
       What's left is a known, accepted gap: a 4-byte fragment of this
       command's own text can still resurface once, stuck to the front
       of the very next client command's echo, producing one harmless
       DCL parse warning (confirmed: the command DCL actually executes
       afterward is unaffected) - see PORTING.md section 42's "Still
       open" list. */
    if (pty->setup_stage == 1) {
        if (datalen >= 2) {
            pty->setup_last2[0] = data[datalen - 2];
            pty->setup_last2[1] = data[datalen - 1];
        } else if (datalen == 1) {
            pty->setup_last2[0] = pty->setup_last2[1];
            pty->setup_last2[1] = data[0];
        }
        if (pty->setup_last2[0] == '$' && pty->setup_last2[1] == ' ') {
            pty->setup_stage = 2;
        }
    }

    for (i = 0; i < datalen && pty->ring_count < RING_SIZE; i++) {
        pty->ring[pty->ring_tail] = data[i];
        pty->ring_tail = (pty->ring_tail + 1) % RING_SIZE;
        pty->ring_count++;
    }
    /* If the ring filled before consuming the whole chunk, the remainder is
       lost - the backpressure check below should make this rare (it only
       happens if a single chunk plus however much was already queued
       exceeds RING_SIZE), not silent in the sense of being undiagnosable:
       logged once rather than per-byte. */
    if (i < datalen) {
        dropbear_log(LOG_WARNING, "vms_pty: ring buffer overflow, dropped %d byte(s)",
                     datalen - i);
    }

    signal_pipe(pty);

    if (RING_SIZE - pty->ring_count >= STAGE_LEN) {
        queue_read(pty);
    } else {
        pty->read_paused = 1;
    }
}

/* AST completion for PTD$WRITE: just clears the in-flight flag.
 *
 * PORTING.md section 31/32 tried supplying PTD$WRITE's echobuf here
 * (matching DEC's own SYS$EXAMPLES:LOGGER.C) and draining it into the ring
 * - built, tested, confirmed to make no difference to the actual bug
 * (section 32), then left in on the theory it was harmless. Section 36
 * found it wasn't harmless after all: with it in, a fresh regression
 * appeared in the previously-reliable *fast/bulk* login path too, not just
 * the already-broken slow one. Reverted back to this simpler, originally-
 * proven form while section 35/36's real fixes (vms_pty_write_ready(),
 * and not closing the channel on a spurious EAGAIN) are isolated and
 * verified on their own. */
static void vms_pty_write_ast(unsigned long astprm)
{
    VmsPty *pty = (VmsPty *)astprm;
    pty->write_busy = 0;
    /* Wake the event loop so it notices it can write more - our writefd is
       always select()-writable regardless, so this isn't strictly required
       for correctness, only for prompt latency. */
    signal_pipe(pty);
}

int vms_make_selfpipe(int *read_fd_out, int *write_fd_out)
{
    int listen_fd, write_fd, read_fd;
    struct sockaddr_in addr;
    unsigned int addrlen;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(listen_fd); return -1; }
    addrlen = sizeof(addr);
    if (getsockname(listen_fd, (struct sockaddr *)&addr, &addrlen) < 0) { close(listen_fd); return -1; }
    if (listen(listen_fd, 1) < 0) { close(listen_fd); return -1; }

    write_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (write_fd < 0) { close(listen_fd); return -1; }
    if (connect(write_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(listen_fd); close(write_fd); return -1;
    }

    addrlen = sizeof(addr);
    read_fd = accept(listen_fd, (struct sockaddr *)&addr, &addrlen);
    close(listen_fd);
    if (read_fd < 0) { close(write_fd); return -1; }

    *read_fd_out = read_fd;
    *write_fd_out = write_fd;
    return 0;
}

VmsPty *vms_pty_create(char *devname, unsigned devname_len)
{
    VmsPty *pty;
    int status;
    unsigned long inadr[2];
    unsigned long base, aligned_start;
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];

    pty = (VmsPty *)m_malloc(sizeof(VmsPty));
    memset(pty, 0, sizeof(*pty));
    pty->pipe_rd = pty->pipe_wr = -1;

    base = (unsigned long)pty->io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    pty->read_stage = (char *)aligned_start;
    pty->write_stage = pty->read_stage + PAGES_PER_REGION * PAGE_SIZE;
    pty->echo_stage = pty->write_stage + PAGES_PER_REGION * PAGE_SIZE;
    inadr[0] = aligned_start;
    inadr[1] = aligned_start + IOBUF_PAGES * PAGE_SIZE - 1;

    {
        struct vms_tt_chars tt_chars;
        memset(&tt_chars, 0, sizeof(tt_chars));
        tt_chars.tt_class = 66;
        tt_chars.tt_type = 0;
        tt_chars.tt_characteristics[0] = 0xA0;
        tt_chars.tt_characteristics[1] = 0x12;
        tt_chars.tt_characteristics[2] = 0x00;
        tt_chars.tt_extended = 0x00001002;
        tt_chars.tt_page_width = 80;
        tt_chars.tt_length = 24;
        status = PTD$CREATE(&pty->chan, 0, &tt_chars, sizeof(tt_chars), 0, 0, 0, inadr);
    }
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_create: PTD$CREATE failed, status=%%X%08lX",
                     (unsigned long)status);
        m_free(pty);
        return NULL;
    }

    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = devname_len - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devname;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, pty->chan, 0, item_list, 0, 0, 0, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_create: SYS$GETDVIW failed, status=%%X%08lX",
                     (unsigned long)status);
        PTD$DELETE(pty->chan);
        m_free(pty);
        return NULL;
    }
    devname[devnam_len < devname_len - 1 ? devnam_len : devname_len - 1] = '\0';

    return pty;
}

/* Looks up a username's authentication/environment data via SYS$GETUAI,
 * hashes candidate_pwd the same way (SYS$HASH_PASSWORD) and compares it
 * against the stored hash - the documented, VAX-compatible technique for
 * emulating LOGINOUT's own authentication without its interactive dialog
 * (PORTING.md section 41; VMS's newer $ACM/$ACMW, which LOGINOUT uses
 * internally on current OpenVMS, doesn't exist on VAX - confirmed by a
 * link test). Zeroes candidate_pwd's own stack copy before returning
 * regardless of outcome. Returns 1 and fills *uic/privmask/pri/quota_buf
 * on success, 0 otherwise (bad password, disabled account, or lookup
 * failure - all treated the same to the caller, matching LOGINOUT's own
 * generic "authorization failure"). quota_buf must be at least
 * VMS_QUOTA_BUF_LEN bytes; *quota_len gets the actual length used. */
#define VMS_QUOTA_BUF_LEN 128
static int vms_authenticate(const char *username, char *candidate_pwd,
                             unsigned long *uic_out, unsigned long privmask_out[2],
                             long *pri_out, unsigned char *quota_buf, unsigned *quota_len,
                             char *homedir_out, unsigned homedir_out_len)
{
    struct dsc$descriptor_s usr_dsc;
    struct getdvi_item items[17]; /* 16 real items + 1 zeroed terminator */
    int n = 0, status;
    unsigned long contxt = 0xffffffffUL;
    struct iosb getuai_iosb;
    unsigned char alg = 0;
    unsigned short salt = 0;
    unsigned long stored_pwd[2] = {0, 0};
    unsigned long computed_pwd[2] = {0, 0};
    unsigned long flags = 0;
    long pri = 4;
    unsigned long biolm = 18, diolm = 18, tqcnt = 10, astlm = 20, enqlm = 20,
                  fillm = 40, wsquota = 512, dfwscnt = 256, wsextent = 1024,
                  pgflquota = 40000, bytlm = 40000, jtquota = 4096;
    unsigned offset;
    unsigned char *qp;
    struct dsc$descriptor_s pwd_dsc;
    char upper_username[33];
    unsigned ui;

    memset(uic_out, 0, sizeof(*uic_out));
    privmask_out[0] = privmask_out[1] = 0;

    /* VMS usernames are canonically uppercase in SYSUAF - PURDY_S folds
       the username into the password hash, so a lowercase-vs-uppercase
       mismatch here would silently compute a different hash even with
       the exact right password (PORTING.md section 42's own worked
       example upcases via STR$UPCASE before hashing, for this reason). */
    for (ui = 0; ui < sizeof(upper_username) - 1 && username[ui]; ui++) {
        char c = username[ui];
        upper_username[ui] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    upper_username[ui] = '\0';

    usr_dsc.dsc$w_length = (unsigned short)strlen(upper_username);
    usr_dsc.dsc$b_dtype = DSC$K_DTYPE_T; usr_dsc.dsc$b_class = DSC$K_CLASS_S;
    usr_dsc.dsc$a_pointer = upper_username;

    memset(items, 0, sizeof(items));
#define ADD_ITEM(code, addr, len) \
    do { items[n].buflen = (unsigned short)(len); items[n].itmcod = (code); \
         items[n].bufaddr = (addr); items[n].retlenaddr = 0; n++; } while (0)
    ADD_ITEM(UAI$_SALT, &salt, sizeof(salt));
    ADD_ITEM(UAI$_ENCRYPT, &alg, sizeof(alg));
    ADD_ITEM(UAI$_PWD, stored_pwd, sizeof(stored_pwd));
    ADD_ITEM(UAI$_UIC, uic_out, sizeof(*uic_out));
    ADD_ITEM(UAI$_PRIV, privmask_out, sizeof(unsigned long) * 2);
    ADD_ITEM(UAI$_FLAGS, &flags, sizeof(flags));
    ADD_ITEM(UAI$_PRI, &pri, sizeof(pri));
    ADD_ITEM(UAI$_BIOLM, &biolm, sizeof(biolm));
    ADD_ITEM(UAI$_DIOLM, &diolm, sizeof(diolm));
    ADD_ITEM(UAI$_TQCNT, &tqcnt, sizeof(tqcnt));
    ADD_ITEM(UAI$_ASTLM, &astlm, sizeof(astlm));
    ADD_ITEM(UAI$_ENQLM, &enqlm, sizeof(enqlm));
    ADD_ITEM(UAI$_FILLM, &fillm, sizeof(fillm));
    ADD_ITEM(UAI$_WSQUOTA, &wsquota, sizeof(wsquota));
    ADD_ITEM(UAI$_DFWSCNT, &dfwscnt, sizeof(dfwscnt));
    ADD_ITEM(UAI$_WSEXTENT, &wsextent, sizeof(wsextent));
#undef ADD_ITEM

    status = SYS$GETUAI(0, &contxt, &usr_dsc, items, &getuai_iosb, 0, 0);
    if (!(status & 1)) {
        memset(candidate_pwd, 0, strlen(candidate_pwd));
        return 0;
    }

    /* A second GETUAI call for the remaining quotas - the item list above
       already has 16 slots filled (this port's struct getdvi_item array
       size), PGFLQUOTA/BYTLM/JTQUOTA need their own call. Also fetches
       UAI$_DEFDEV/UAI$_DEFDIR here (PORTING.md section 42's "Still open" -
       DCL.EXE run directly, with no LOGINOUT, defaults to
       SYS$SYSROOT:[SYSMGR], not the account's real home directory;
       confirmed directly via SHOW DEFAULT over a real session). These are
       counted strings, not fixed-size numeric items - buflen is the
       buffer's capacity, retlenaddr gets the actual returned length. */
    {
        struct getdvi_item items2[6];
        char defdev[16], defdir[64];
        unsigned short defdev_len = 0, defdir_len = 0;
        memset(items2, 0, sizeof(items2));
        memset(defdev, 0, sizeof(defdev));
        memset(defdir, 0, sizeof(defdir));
        items2[0].buflen = sizeof(pgflquota); items2[0].itmcod = UAI$_PGFLQUOTA; items2[0].bufaddr = &pgflquota;
        items2[1].buflen = sizeof(bytlm); items2[1].itmcod = UAI$_BYTLM; items2[1].bufaddr = &bytlm;
        items2[2].buflen = sizeof(jtquota); items2[2].itmcod = UAI$_JTQUOTA; items2[2].bufaddr = &jtquota;
        items2[3].buflen = sizeof(defdev) - 1; items2[3].itmcod = UAI$_DEFDEV;
        items2[3].bufaddr = defdev; items2[3].retlenaddr = &defdev_len;
        items2[4].buflen = sizeof(defdir) - 1; items2[4].itmcod = UAI$_DEFDIR;
        items2[4].bufaddr = defdir; items2[4].retlenaddr = &defdir_len;
        contxt = 0xffffffffUL;
        status = SYS$GETUAI(0, &contxt, &usr_dsc, items2, &getuai_iosb, 0, 0);
        if (!(status & 1)) {
            memset(candidate_pwd, 0, strlen(candidate_pwd));
            return 0;
        }
        /* Confirmed via a raw hex dump (this session): UAI$_DEFDEV/
           UAI$_DEFDIR don't come back as plain C strings at all - byte 0
           is a length count, followed by exactly that many real
           characters (e.g. 05 'D' 'U' 'A' '1' ':' for "DUA1:"), then
           unrelated padding - retlenaddr just reports the buffer as fully
           written, not the real content length. Unpack the counted-string
           format directly instead of trying to trim whitespace off what
           looked like (but wasn't) a space-padded C string. */
        {
            unsigned char dev_n = (unsigned char)defdev[0];
            unsigned char dir_n = (unsigned char)defdir[0];
            if (dev_n > sizeof(defdev) - 2) dev_n = sizeof(defdev) - 2;
            if (dir_n > sizeof(defdir) - 2) dir_n = sizeof(defdir) - 2;
            memmove(defdev, defdev + 1, dev_n);
            defdev[dev_n] = '\0';
            memmove(defdir, defdir + 1, dir_n);
            defdir[dir_n] = '\0';
        }
        snprintf(homedir_out, homedir_out_len, "%s%s", defdev, defdir);
    }

    if (flags & UAI$M_DISACNT) {
        memset(candidate_pwd, 0, strlen(candidate_pwd));
        return 0;
    }

    /* VMS passwords are case-insensitive by default (upcased before
       hashing/storing, unless the account has mixed-case passwords
       enabled) - uppercase here too, same reasoning as the username
       above, so a correct password typed in its natural case still
       matches the hash AUTHORIZE/LOGINOUT computed from the uppercased
       form. */
    for (ui = 0; ui < strlen(candidate_pwd); ui++) {
        char c = candidate_pwd[ui];
        if (c >= 'a' && c <= 'z') candidate_pwd[ui] = (char)(c - 'a' + 'A');
    }
    pwd_dsc.dsc$w_length = (unsigned short)strlen(candidate_pwd);
    pwd_dsc.dsc$b_dtype = DSC$K_DTYPE_T; pwd_dsc.dsc$b_class = DSC$K_CLASS_S;
    pwd_dsc.dsc$a_pointer = candidate_pwd;
    status = SYS$HASH_PASSWORD(&pwd_dsc, alg, salt, &usr_dsc, computed_pwd);
    memset(candidate_pwd, 0, strlen(candidate_pwd));
    if (!(status & 1)) return 0;

    if (computed_pwd[0] != stored_pwd[0] || computed_pwd[1] != stored_pwd[1]) {
        return 0;
    }

    *pri_out = pri;

    /* PQL$ quota list: {1-byte code, 4-byte value} pairs, PQL$_LISTEND-
       terminated - built as raw bytes (not a struct) to avoid relying on
       this compiler's struct-packing behavior for an unaligned byte+
       longword layout (PORTING.md section 42). */
    qp = quota_buf;
    offset = 0;
#define ADD_QUOTA(code, value) \
    do { qp[offset++] = (code); memcpy(qp + offset, &(value), 4); offset += 4; } while (0)
    ADD_QUOTA(PQL$_ASTLM, astlm);
    ADD_QUOTA(PQL$_BIOLM, biolm);
    ADD_QUOTA(PQL$_BYTLM, bytlm);
    ADD_QUOTA(PQL$_DIOLM, diolm);
    ADD_QUOTA(PQL$_FILLM, fillm);
    ADD_QUOTA(PQL$_PGFLQUOTA, pgflquota);
    ADD_QUOTA(PQL$_TQELM, tqcnt);
    ADD_QUOTA(PQL$_WSQUOTA, wsquota);
    ADD_QUOTA(PQL$_WSDEFAULT, dfwscnt);
    ADD_QUOTA(PQL$_ENQLM, enqlm);
    ADD_QUOTA(PQL$_WSEXTENT, wsextent);
    ADD_QUOTA(PQL$_JTQUOTA, jtquota);
#undef ADD_QUOTA
    qp[offset++] = PQL$_LISTEND;
    *quota_len = offset;

    return 1;
}

/* Spawns DCL.EXE directly (not LOGINOUT.EXE - confirmed in PORTING.md
 * section 40 that this is what actually delivers a working "$" prompt
 * over this pty; LOGINOUT.EXE under PRC$M_INTER never does) with the
 * now-authenticated account's real UIC/privileges/quotas/base priority,
 * via PRC$M_DETACH alone (no PRC$M_INTER - that's the flag confirmed to
 * break this). Starts the normal async PTD$READ/self-pipe machinery
 * once spawned. Returns 0 on success, -1 on failure (pty->eof is also
 * set on failure, for callers that check that instead). */
static int vms_pty_spawn_dcl(VmsPty *pty, unsigned long uic,
                              unsigned long privmask[2], long pri,
                              unsigned char *quota_buf, unsigned quota_len)
{
    int status;
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:DCL.EXE";
    char devname[65];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];
    static unsigned long proc_counter = 0;
    char procnam_str[16];

    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = sizeof(devname) - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devname;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, pty->chan, 0, item_list, 0, 0, 0, 0);
    if (!(status & 1)) { pty->eof = 1; return -1; }
    devname[devnam_len < sizeof(devname) - 1 ? devnam_len : sizeof(devname) - 1] = '\0';

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;
    io_dsc.dsc$w_length = (unsigned short)strlen(devname);
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = devname;

    /* VAXSSHnn, auto-incrementing - SYS$CREPRC requires an explicit procnam
       for a detached process (auto-naming only works for subprocesses). */
    proc_counter = (proc_counter + 1) % 100;
    snprintf(procnam_str, sizeof(procnam_str), "VAXSSH%02lu", proc_counter);
    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pty->pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc,
                         privmask, quota_buf, &procnam_dsc, uic, pri, 0,
                         PRC$M_DETACH);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_spawn_dcl: SYS$CREPRC failed, status=%%X%08lX",
                     (unsigned long)status);
        pty->eof = 1;
        return -1;
    }

    pty->logged_in = 1;
    /* PORTING.md section 42: setup_stage 1 holds vms_pty_read_ast() in a
       hidden mode until DCL's first "$" prompt - see there for why. */
    pty->setup_stage = (pty->home_dir[0] != '\0') ? 1 : 0;
    pty->setup_last2[0] = pty->setup_last2[1] = 0;
    queue_read(pty);
    return 0;
}

/* Resets the pre-login line-collection state back to "waiting for a
   username", optionally after writing a failure message - shared by
   "wrong password" and "account disabled" outcomes, which this port
   deliberately doesn't distinguish to the remote user (matching
   LOGINOUT's own generic "User authorization failure" behaviour). */
static void vms_login_retry_or_give_up(VmsPty *pty)
{
    pty->login_attempts++;
    if (pty->login_attempts >= VMS_LOGIN_MAX_ATTEMPTS) {
        synth_append_str(pty, "\r\n%LOGIN-F-TOOMANY, too many login failures\r\n");
        pty->eof = 1;
        signal_pipe(pty);
        return;
    }
    synth_append_str(pty, "\r\n%LOGIN-F-INVPWD, user authorization failure\r\n\r\nUsername: ");
    pty->collecting_password = 0;
    pty->line_len = 0;
    signal_pipe(pty);
}

int vms_pty_start(VmsPty *pty)
{
    if (vms_make_selfpipe(&pty->pipe_rd, &pty->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_pty_start: make_selfpipe failed");
        return -1;
    }

    /* PORTING.md sections 40-42: don't spawn anything yet - LOGINOUT.EXE's
       own interactive Username:/Password: dialog never delivers its final
       "$" prompt over this pty (confirmed root cause: PRC$M_INTER, needed
       to make LOGINOUT show that dialog at all). Collect and validate
       credentials this port's own way first (vms_pty_write() below), then
       spawn DCL.EXE directly once authenticated. */
    pty->logged_in = 0;
    pty->collecting_password = 0;
    pty->login_attempts = 0;
    pty->line_len = 0;

    /* PORTING.md section 42: svr-chansession.c's sesscheckclose() treats
       chansess->pid == 0 (from vms_pty_pid(), below) as "the session
       already exited" - a real, nonzero SYS$CREPRC pid used to arrive
       here immediately, since vms_pty_start() used to spawn LOGINOUT
       synchronously. Now that spawning is deferred until after
       authentication, pid would stay 0 for the whole pre-login dialog,
       making common-channel.c close channel->writefd right away (found
       by adding diagnostic logging and seeing common_recv_msg_channel_data
       get called with fd=-1 for the very first keystroke - the client's
       typed username was being silently dropped, not lost in this port's
       own code). A dummy nonzero sentinel here keeps that contract true
       throughout pre-login; vms_pty_spawn_dcl() overwrites it with the
       real pid once DCL.EXE actually starts. */
    pty->pid = 1;

    synth_append_str(pty, "\r\nUsername: ");
    signal_pipe(pty);

    return pty->pipe_rd;
}

/* Drains the pre-login synthetic output buffer (prompts/echo/failure
   messages written by vms_login_process_byte() below) - used in place
   of the real PTD$READ-fed ring buffer until logged_in. */
static int vms_pty_read_prelogin(VmsPty *pty, void *buf, unsigned len)
{
    char drain[64];
    unsigned copied = 0;

    while (read(pty->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }

    if (pty->synth_len == 0) {
        if (pty->eof) return 0;
        errno = EAGAIN;
        return -1;
    }

    while (copied < len && pty->synth_len > 0) {
        ((unsigned char *)buf)[copied++] = pty->synth_out[pty->synth_head];
        pty->synth_head = (pty->synth_head + 1) % sizeof(pty->synth_out);
        pty->synth_len--;
    }

    if (pty->synth_len > 0 || pty->eof) {
        signal_pipe(pty);
    }

    return (int)copied;
}

static int vms_pty_read_running(VmsPty *pty, void *buf, unsigned len)
{
    char drain[64];
    unsigned copied;
    int is_eof, need_requeue, more_left;

    /* Always drain whatever's waiting on the self-pipe - level-triggered
       select() will fire again immediately if more than this is left, so a
       partial drain here is harmless, just an extra loop iteration. */
    while (read(pty->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }

    /* Critical section: ring_head/ring_count (and read_paused) are also
       touched by vms_pty_read_ast(), which can be delivered mid-instruction
       in the middle of this function's own non-atomic updates to the same
       fields (see the struct comment above). Disabling ASTs for the
       calling access mode makes this function atomic with respect to that
       AST - it can still fire, just not until SYS$SETAST(1) re-enables it. */
    SYS$SETAST(0);

    if (pty->ring_count == 0) {
        is_eof = pty->eof;
        SYS$SETAST(1);
        if (is_eof) return 0;
        errno = EAGAIN;
        return -1;
    }

    copied = 0;
    while (copied < len && pty->ring_count > 0) {
        ((unsigned char *)buf)[copied++] = pty->ring[pty->ring_head];
        pty->ring_head = (pty->ring_head + 1) % RING_SIZE;
        pty->ring_count--;
    }

    need_requeue = pty->read_paused && RING_SIZE - pty->ring_count >= STAGE_LEN;
    if (need_requeue) {
        pty->read_paused = 0;
    }
    more_left = pty->ring_count > 0;

    SYS$SETAST(1);

    /* queue_read() issues a system service call - fine to do with ASTs
       back on, no need to hold the critical section open for it. */
    if (need_requeue) {
        queue_read(pty);
    }
    /* If there's still buffered data this call didn't return (len was
       smaller than what was available), make sure the event loop comes
       back for it even though we've just drained the signal that would
       otherwise have told it to. A new chunk arriving between the check
       above and here would also have called signal_pipe() itself, so at
       worst this is a harmless redundant wakeup, never a missed one. */
    if (more_left) {
        signal_pipe(pty);
    }

    return (int)copied;
}

static int vms_pty_write_running(VmsPty *pty, const void *buf, unsigned len)
{
    int status;
    unsigned n;

    if (pty->write_busy) return 0;
    if (pty->eof) { errno = EIO; return -1; }

    n = len < (STAGE_LEN - WRITE_PAD_LEN) ? len : (STAGE_LEN - WRITE_PAD_LEN);
    if (n == 0) return 0;

    /* PORTING.md section 37: every PTD$WRITE to this pty genuinely loses
     * its first WRITE_PAD_LEN bytes - confirmed directly via PTD$READ's
     * own io->count being exactly WRITE_PAD_LEN bytes short of what was
     * written (e.g. an 8-byte write echoes only 5 - "SSH\r\n", the first 4
     * of "TESTSSH\r" gone), not an indexing bug in this file: the real
     * data the caller asked us to send is copied intact, past a
     * disposable WRITE_PAD_LEN-byte prefix that absorbs the loss. The
     * prefix itself never appears in echo, and - confirmed via a real
     * end-to-end login reaching a genuine Password: prompt with the full,
     * untruncated username - never becomes part of what LOGINOUT treats
     * as the actual typed line either. */
    memset(pty->write_stage, 'X', WRITE_PAD_LEN);
    memcpy(pty->write_stage + WRITE_PAD_LEN, buf, n);

    pty->write_busy = 1;
    status = PTD$WRITE(pty->chan, vms_pty_write_ast, (unsigned long)pty,
                        pty->write_stage, (unsigned short)(n + WRITE_PAD_LEN), 0, 0);
    if (!(status & 1)) {
        pty->write_busy = 0;
        dropbear_log(LOG_WARNING, "vms_pty_write: PTD$WRITE failed, status=%%X%08lX",
                     (unsigned long)status);
        errno = EIO;
        return -1;
    }

    return (int)n;
}

/* Processes one byte of remote-user keyboard input during the pre-login
   dialog (PORTING.md sections 40-42): basic line editing (backspace),
   echo for the username line only (matches NOECHO on a real VMS password
   prompt - dropbear requested a server-side pty, so the SSH client isn't
   echoing locally either), and triggers authentication once a password
   line completes. */
static void vms_login_process_byte(VmsPty *pty, unsigned char c)
{
    if (c == '\r' || c == '\n') {
        pty->line_buf[pty->line_len] = '\0';
        if (!pty->collecting_password) {
            if (pty->line_len == 0) {
                synth_append_str(pty, "\r\nUsername: ");
                return;
            }
            memcpy(pty->pending_username, pty->line_buf, pty->line_len + 1);
            pty->collecting_password = 1;
            pty->line_len = 0;
            synth_append_str(pty, "\r\nPassword: ");
        } else {
            unsigned long uic, privmask[2];
            long pri;
            unsigned char quota_buf[VMS_QUOTA_BUF_LEN];
            unsigned quota_len;
            char pwd_copy[VMS_LOGIN_LINE_MAX + 1];

            memcpy(pwd_copy, pty->line_buf, pty->line_len + 1);
            pty->line_len = 0;
            synth_append_str(pty, "\r\n");

            if (vms_authenticate(pty->pending_username, pwd_copy, &uic, privmask,
                                  &pri, quota_buf, &quota_len,
                                  pty->home_dir, sizeof(pty->home_dir))) {
                memset(pty->pending_username, 0, sizeof(pty->pending_username));
                vms_pty_spawn_dcl(pty, uic, privmask, pri, quota_buf, quota_len);
            } else {
                vms_login_retry_or_give_up(pty);
            }
            memset(pwd_copy, 0, sizeof(pwd_copy));
        }
        return;
    }

    if (c == 0x7f || c == 0x08) { /* DEL or BS */
        if (pty->line_len > 0) {
            pty->line_len--;
            if (!pty->collecting_password) synth_append_str(pty, "\b \b");
        }
        return;
    }

    if (c < 0x20 || c >= 0x7f) return; /* ignore other control characters */

    if (pty->line_len < VMS_LOGIN_LINE_MAX) {
        pty->line_buf[pty->line_len++] = (char)c;
        if (!pty->collecting_password) synth_append(pty, (char *)&c, 1);
    }
}

static int vms_pty_write_prelogin(VmsPty *pty, const void *buf, unsigned len)
{
    const unsigned char *p = (const unsigned char *)buf;
    unsigned i;

    for (i = 0; i < len; i++) {
        vms_login_process_byte(pty, p[i]);
        if (pty->logged_in || pty->eof) { i++; break; }
    }
    signal_pipe(pty);

    /* If authentication completed mid-buffer (a fast/scripted client sent
       more than one line in one packet), forward whatever's left to the
       now-real session instead of dropping it. */
    if (pty->logged_in && i < len) {
        vms_pty_write_running(pty, p + i, len - i);
    }

    return (int)len;
}

int vms_pty_read(VmsPty *pty, void *buf, unsigned len)
{
    if (!pty->logged_in) return vms_pty_read_prelogin(pty, buf, len);
    /* PORTING.md section 42: perform the deferred "SET DEFAULT" write
       here, in mainline context (not the PTD$READ completion AST that
       noticed the prompt and set setup_stage to 2 - see the comment at
       that call site for why). */
    if (pty->setup_stage == 2 && !pty->write_busy) {
        char cmd[96];
        int n = snprintf(cmd, sizeof(cmd), "SET DEFAULT %s\r", pty->home_dir);
        if (vms_pty_write_running(pty, cmd, (unsigned)n) > 0) {
            pty->setup_stage = 0;
        }
    }
    return vms_pty_read_running(pty, buf, len);
}

int vms_pty_write(VmsPty *pty, const void *buf, unsigned len)
{
    if (!pty->logged_in) {
        if (pty->eof) { errno = EIO; return -1; }
        return vms_pty_write_prelogin(pty, buf, len);
    }
    /* PORTING.md section 42: hold off on any real client keystroke while
       the post-login "SET DEFAULT" setup is still in flight (setup_stage
       1 = waiting for DCL's first prompt to send it). Without this, a
       client that sends its own first command right after seeing ANY "$"
       in the stream (DCL/SYLOGIN.COM output is full of them, e.g.
       "F$VERIFY") can race this port's own injected write, interleaving
       the two on DCL's single input stream - confirmed directly: a
       fragment of the injected command's own argument text ended up
       prepended to the client's next command, as a real (if harmless)
       DCL parse error, not just a display artifact. EAGAIN here is
       already a tolerated, retried condition (see the write_busy case
       just below and PORTING.md sections 34-36), so this is the same
       backpressure mechanism, not a new one. */
    if (pty->setup_stage != 0) { errno = EAGAIN; return -1; }
    return vms_pty_write_running(pty, buf, len);
}

void vms_pty_close(VmsPty *pty)
{
    if (!pty) return;
    PTD$DELETE(pty->chan);
    if (pty->pipe_rd >= 0) close(pty->pipe_rd);
    if (pty->pipe_wr >= 0) close(pty->pipe_wr);
    m_free(pty);
}

int vms_pty_is_eof(VmsPty *pty)
{
    return pty->eof;
}

int vms_pty_write_ready(VmsPty *pty)
{
    return !pty->write_busy && pty->setup_stage == 0;
}

unsigned long vms_pty_pid(VmsPty *pty)
{
    return pty->pid;
}

#endif /* __VMS */
