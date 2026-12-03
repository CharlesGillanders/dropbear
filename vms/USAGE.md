# Using the VMS Dropbear SSH port, as of 2026-12-03

This is the practical "how do I actually run this" companion to `PORTING.md`
(which documents *how* the port works and what was fixed to get here).
It covers what's real today: build, install, start the listener, connect,
and exactly where the honest limits are.

**Status in one line:** a real SSH client can complete a full handshake,
authenticate by public key against a real VMS account, and reach that
account's genuine `LOGINOUT` session over a pty — see PORTING.md §§20-21.
No one has typed a VMS password over this yet, and non-pty command
execution (`ssh host command`) isn't implemented.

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

**Permanent, via `SYSTARTUP_VMS.COM` — currently DISABLED (2026-12-03),
see below.** Two DCL files, following this project's existing `GNU_CC`
startup-hook pattern (`vmsconf/systartup_vms.com`):

- `DUA1:[DB.ETC]DROPBEAR_STARTUP.COM` — defines the `DBRANDOM_SEED`
  logical system-wide (lost on every reboot otherwise) and spawns the
  loop below via `SPAWN/NOWAIT` (this system's batch queue manager isn't
  running — `SHOW QUEUE/BATCH` → `%JBC-E-JOBQUEDIS` — so this is the
  standard VMS idiom in its place, not a batch job).
- `DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM` — `DROPBEAR "-F" "-R"` in a
  `GOTO`-loop, so the same DCL subprocess just keeps relaunching the
  server image after every connection, forever.

Wired into `SYSTARTUP_VMS.COM` with a guarded call, same shape as the
existing `GNU_CC` block:

```
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_STARTUP.COM") .NES. "" THEN @DUA1:[DB.ETC]DROPBEAR_STARTUP.COM
```

**Verified working when run interactively (2026-12-03):** ran
`DROPBEAR_STARTUP.COM` directly from a DCL session; it spawned a
`DROPBEAR_SSH` process (`SHOW SYSTEM`) sitting in `LEF` (blocked in
`accept()`); a real `ssh` client authenticated through it; the same
process (same PID) looped back to `LEF` afterward with no manual
restart; a second connection was then served the same way.

**But a real `vaxctl stop`/boot cycle found two real bugs** (PORTING.md
§23) that interactive testing never exercised: (1) the `SPAWN` without
`/INPUT`/`/OUTPUT` shared the console with the never-exiting listener
subprocess and wedged the whole boot — fixed by redirecting both
streams away from the console; (2) with that fixed, boot-time `SPAWN`
still hits a genuine CPU busy-loop (confirmed via flat host-level disk
I/O counters alongside sustained high CPU — not real work), root cause
still unknown. **The `SPAWN` line in `DROPBEAR_STARTUP.COM` is
currently commented out** pending a fix — only the `DBRANDOM_SEED`
logical definition runs automatically at boot. Start the listener
manually (below) for now.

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

- **No completed login.** Nobody has typed the real VMS password over
  this; the port stops deliberately at `Username:`/`Password:`.
- **`ssh host command` / non-interactive exec** isn't implemented —
  only an interactive pty session.
- **No window-size (`IO$_SETMODE`) support** — a resize during a
  session won't propagate.
- **No `PTD$CANCEL`** on teardown for in-flight pty reads/writes.
- **Exit status is nominal, not real** — `LOGINOUT`'s actual exit code
  isn't propagated back over the SSH channel yet.
- **Pty writes retry in a busy loop** (inefficient, not yet fixed).
- **`TCP_NODELAY`'s value is an unverified guess.**
- Restarting across an actual VAX reboot (not just a direct
  `DROPBEAR_STARTUP.COM` invocation) hasn't been separately verified.

See `PORTING.md` §§17-21 for the full detail behind each of these.
