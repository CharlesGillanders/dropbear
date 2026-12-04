# Using the VMS Dropbear SSH port, as of 2026-12-03

This is the practical "how do I actually run this" companion to `PORTING.md`
(which documents *how* the port works and what was fixed to get here).
It covers what's real today: build, install, start the listener, connect,
and exactly where the honest limits are.

**Status in one line:** a real SSH client can complete a full handshake,
authenticate by public key against a real VMS account, and reach that
account's genuine `LOGINOUT` session over a pty — see PORTING.md §§20-21.
The listener now auto-starts reliably on boot (§27, via `SYLOGIN.COM`,
not `SYSTARTUP_VMS.COM` — see below). **A humanly-paced, typed login
does not yet work**: it hangs for exactly `LGI_RETRY_TMO` (20s by
default) after the last keystroke, then fails. Root cause (PORTING.md
§32, confirmed by directly observing `LOGINOUT`'s own read-event ASTs):
its single read for the username field never re-wakes to notice
characters arriving via separate `PTD$WRITE` calls, only resolving via
its own timeout — a VMS pseudoterminal driver timing gap, not something
fixable from this port's own code without VMS kernel source. Reproducible
on demand via the disposable `TESTSSH` account
(`real_login_repro.py --slow`) — stick to unattended/no-input connections for
now. Non-pty
command execution (`ssh host command`) isn't implemented either.

## 1. Build and install (on the VAX, via `vaxctl`)

The build is DEC C, split crypto (section 4/"middle route" in `CLAUDE.md`)
already compiled into `DUA1:[DB.OBJ]CRYPTO.OLB`. From the host:

```
cd /home/charles/Documents/vaxssh/dropbear
sh vms/stage.sh && sh vms/stage_server.sh && sh vms/upload.sh
```

Then on the VAX (`vaxctl run`, generous `--timeout`, this is a slow VAX):

```
@DUA1:[DB.VMS]BUILD_SERVER
@DUA1:[DB.VMS]BUILD_SERVER LINK
```

Result: `DUA1:[DB.OBJ]DROPBEAR.EXE`. (`BUILD_SERVER ONE file.C` recompiles
a single changed source file instead of the whole set.)

## 2. One-time setup on the VAX

Needed once per fresh disk set (a `vaxctl reset` wipes `DUA1:[DB...]`,
so this repeats after one):

- **Host key.** Dropbear generates one lazily on first run with `-R`; no
  separate step needed (see step 3).
- **Entropy seed file.** `DUA1:[DB.ETC]DROPBEAR_SEED.DAT` must exist and
  be seeded with real randomness before the server will start — see
  PORTING.md §12. Protection should be owner-only.
- **A VMS account to log into**, with its own `[.SSH]AUTHORIZED_KEYS.`
  file. This port's fixed convention (§21): for account `CHARLES` with
  home `DUA1:[CHARLES]`, the key file is
  `DUA1:[CHARLES.SSH]AUTHORIZED_KEYS.`, one `ssh-rsa ...` line per key
  (standard `authorized_keys` format). The home directory itself must
  **not** be group- or world-writable (`SET PROTECTION`), or
  `checkpubkeyperms()` correctly refuses the key.

## 3. Starting the listener

The server is `NON_INETD_MODE` (PORTING.md §20): it listens itself, one
connection per process invocation (no `fork()` on this platform), and
relies on something external to relaunch it after each connection ends.

**Permanent, via `SYLOGIN.COM` (not `SYSTARTUP_VMS.COM` — see why
below).** Two DCL files, following this project's existing `GNU_CC`
startup-hook pattern (`vmsconf/systartup_vms.com` /
`vmsconf/sylogin.com`):

- `DUA1:[DB.ETC]DROPBEAR_STARTUP.COM` — guarded to run only once per
  boot (`DROPBEAR_SSH_STARTED` logical), defines the `DBRANDOM_SEED`
  logical system-wide (lost on every reboot otherwise), and spawns the
  loop below via `SPAWN/NOWAIT` (this system's batch queue manager isn't
  running — `SHOW QUEUE/BATCH` → `%JBC-E-JOBQUEDIS` — so this is the
  standard VMS idiom in its place, not a batch job).
- `DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM` — `DROPBEAR "-F" "-R"` in a
  `GOTO`-loop, so the same DCL subprocess just keeps relaunching the
  server image after every connection, forever.

**Why `SYLOGIN.COM` and not `SYSTARTUP_VMS.COM`:** a real `vaxctl
stop`/boot cycle found that running this from `SYSTARTUP_VMS.COM`'s own
process hits a genuine kernel-mode busy-loop (confirmed via PC/PSL
register sampling — `CURMOD=K` the whole time; PORTING.md §24), never
reproduced interactively no matter what was tried (no controlling
terminal, disk-rebuild state, `SPAWN` timing, privilege differences —
all ruled out directly, §§25-27). The practical fix is to not run it
from that context at all: `SYLOGIN.COM` runs on every login, and
`vaxctl start`'s own automatic `SYSTEM` login satisfies the "first
login after boot" trigger, so this is still effectively automatic in
practice. Wired in with a guarded call, same shape as `SYSTARTUP_VMS.COM`'s
`GNU_CC` block, in `SYLOGIN.COM`'s `MODE_BATCH` section:

```
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_STARTUP.COM") .NES. "" THEN @DUA1:[DB.ETC]DROPBEAR_STARTUP.COM
```

**Verified end to end (2026-12-03) across a real `vaxctl stop`/`start`
cycle:** after boot, `SHOW SYSTEM` showed `DROPBEAR_SSH` already
running, correctly blocked in `accept()` (`LEF`, flat CPU — not the
busy-loop); a real `ssh` client authenticated through it; the listener
served the connection and looped back to `LEF` afterward, ready for the
next one, with zero manual intervention anywhere in this sequence.

**Ad hoc (for testing one connection by hand):**

```
$ DROPBEAR "-F" "-R"
```

This serves exactly one connection then exits — re-run it manually for
each test if not using the loop above.

## 4. Connecting

From the host (the VAX's QE0 network is NATed; the host forwards
`2222` → VMS port `22`):

```
ssh -i <private key> -p 2222 CHARLES@127.0.0.1
```

Only the four algorithms in `vms/localoptions.h` are offered
(`diffie-hellman-group14-sha256` / `rsa-sha2-256` / `aes128-ctr` /
`hmac-sha2-256`) — a default-configured OpenSSH 9.6+ client negotiates
all of them with no `-o` flags needed. Auth is public-key only; the
client's key must be the one installed in that account's
`AUTHORIZED_KEYS.` file (step 2).

A successful run shows the real VMS `LOGINOUT` banner and `Username:`
prompt over the SSH session, then times out — **do not type anything
at that prompt**; VMS passwords are out of scope for this port to
handle, by design (standing project rule).

Timing on the real VAX hardware, measured in PORTING.md §20: roughly
8 minutes cold (including host-key generation) down to about 3:48 for
the handshake alone with an existing key. This is slow, expected, and
not yet optimized further (§9/§10 cover the speed-ups tried/explored).

### Requesting a pty matters

`ssh -i <key> -p 2222 CHARLES@127.0.0.1` with a *non-interactive*
client (no tty on stdin, e.g. piped/backgrounded) sends a plain shell
request with no pty — which currently fails cleanly
(`noptycommand`/non-pty execution is unimplemented, PORTING.md §17).
Use an interactive terminal (or `ssh -tt`) to reach the actual pty path
and the `LOGINOUT` banner.

## 5. What doesn't work yet (honest limits)

- **A real (humanly-paced) login hangs.** Reaching `Username:` works;
  typing a real username/password character by character, with natural
  gaps, reliably hangs with no `Password:` prompt ever appearing —
  confirmed to be data arriving too late, not corruption (the "echoes
  duplicated characters" symptom in an earlier version of this note was
  a test-harness artifact: local terminal echo overlapping a partial
  remote echo, not a real bug). Root cause, confirmed directly by
  observing `LOGINOUT`'s own read-event ASTs (PORTING.md §32): its
  single read for the username field never re-wakes to notice
  characters delivered via separate `PTD$WRITE` calls - it only
  resolves via its own `LGI_RETRY_TMO` timeout (20s by default,
  confirmed on this VAX via `SYSGEN`), by which point the client has
  given up. A single bulk write (what every automated/scripted
  connection does) never hits this, since the line's terminator is
  already present in the one write-completion the read naturally
  examines. Tried the OpenVMS I/O User's Reference Manual's documented
  `PTD$WRITE` write-with-echo mechanism (matching `SYS$EXAMPLES:
  LOGGER.C`'s own pattern for character-at-a-time pty input) - genuinely
  implemented, correct, kept - but it doesn't fix this: the driver
  reports zero bytes echoed on every individual write regardless. This
  looks like a VMS pseudoterminal driver timing gap (or its Open SIMH
  emulation) below what's fixable from this port's own code without
  VMS kernel source. Reproducible on demand (no human typing needed)
  against the disposable `TESTSSH` account via
  `dropbear/vms/test/real_login_repro.py --slow`. Because this port
  serves one connection at a time, a hung session also blocks the next
  connection attempt until the listener is restarted.
- **`ssh host command` / non-interactive exec** isn't implemented —
  only an interactive pty session.
- **No window-size (`IO$_SETMODE`) support** — a resize during a
  session won't propagate.
- **No `PTD$CANCEL`** on teardown for in-flight pty reads/writes.
- **Exit status is nominal, not real** — `LOGINOUT`'s actual exit code
  isn't propagated back over the SSH channel yet.
- **Pty writes retry in a busy loop** (inefficient, not yet fixed).
- **`TCP_NODELAY`'s value is an unverified guess.**

See `PORTING.md` §§17-21 and §27 for the full detail behind each of these.
