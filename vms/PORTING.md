# Dropbear on OpenVMS VAX 7.3: Phase 1 findings and proposed build split

Branch `vms` from `DROPBEAR_2026.94`. Everything VMS-specific lives in `vms/`.
Status: split **agreed 2026-12-02**; Phase 2 (crypto build on the VAX) in progress.

## 1. Cut-down configuration: done and interop-tested

`vms/localoptions.h` enables only:

| | |
| --- | --- |
| kex | `diffie-hellman-group14-sha256` |
| host key / signature | `rsa-sha2-256` (2048-bit) |
| cipher | `aes128-ctr` |
| MAC | `hmac-sha2-256` |
| auth | public key only (VMS Username:/Password: follows on the PTY, the memo's "double login") |
| off | curve25519, ECDSA/ECDH, Ed25519, SK keys, ChaCha20-Poly1305, GCM/CBC, SHA-1/SHA-512 MACs, sntrup761/ML-KEM, all forwarding, SFTP, MOTD |

Linux build (`build-linux/`, `--enable-bundled-libtom --disable-zlib`, no utmp/wtmp/lastlog):
`dropbear -Q kex/sig/cipher/mac` lists exactly the four algorithms. Server KEXINIT offers
exactly those plus `kexguess2@matt.ucc.asn.au` and `kex-strict-s-v00@openssh.com`
(Terrapin mitigation). **Stock OpenSSH 9.6p1 with no `-o` options** negotiated all four and
logged in with an RSA key (`Authenticated … using "publickey"`, remote command ran).
This settles the memo's assumption for OpenSSH 9.6. OpenSSH 10.x clients are still
to be checked.

Note: Dropbear's `-D` authorized_keys directory must pass its ownership check all the way
up (no group/world-writable parents), so test keys live in `~/.vaxsim-dbtest/`, not `/tmp`.

## 2. What actually gets linked (Linux link map)

- **libtomcrypt: 21 modules.** aes, ctr_start/encrypt/decrypt, sha256, hmac_init/process/done,
  hash_memory, base64 encode/decode, cipher/hash registry and lookup, crypt_argchk, zeromem.
- **libtommath: 94 modules** (bn_*).
- **Dropbear crypto glue:** bignum.c, rsa.c, genrsa.c, dh_groups.c, ltc_prng.c, crypto_desc.c.
- **Dropbear core:** everything else (session, packet, kex, channels, auth, svr-*).

C RTL calls per group (glibc `__*_chk` names mapped back to the plain function):

| Group | RTL calls |
| --- | --- |
| libtommath | `memcpy` `memset` (+ 128-bit division helpers on x86-64 only) |
| libtomcrypt | `memcmp` `strcmp` `free`; `abort` + `fprintf(stderr)` from `crypt_argchk` |
| crypto glue | `exit` `fputs` `free` `assert` |
| core | 122 functions (sockets, process, users, tty, syslog, time, string) |

## 3. DEC C V6.4 RTL on VMS 7.3: what's missing (`probes/rtl/`)

Probe: every function above declared and referenced, `CC/PREFIX_LIBRARY_ENTRIES=ALL_ENTRIES`,
LINK, read undefined symbols. **88 present, 36 missing.**

Missing, and the plan for each:

| Missing | Plan |
| --- | --- |
| `snprintf` `vsnprintf` | **Implement in `vms/`** (bounded; security-sensitive, test hard) |
| `strlcpy` `strlcat` | Dropbear's `compat.c` already supplies them when absent |
| `explicit_bzero` | Use Dropbear's `m_burn` fallback (volatile loop) |
| `getrandom` | **Replace with the memo's entropy pool** (timers, `$GETJPI`/`$GETSYI`, SHA-256, seed file seeded from the PC). Security-critical |
| `clock_gettime` `nanosleep` | `gettimeofday`/`SYS$GETTIM`; `usleep` (present) |
| `syslog` `openlog` | Log to a file or OPCOM from `vms/` |
| `getaddrinfo` | Not needed in inetd mode (`-i`). Odd: `freeaddrinfo`/`getnameinfo`/`gai_strerror` *are* present; verify before relying on them |
| `fork` `daemon` `setsid` | Not used: inetd mode under the TCP/IP auxiliary server, one process per connection |
| `openpty` `tcgetattr` `tcsetattr` | **Replace with `PTD$CREATE` + `IO$_SETMODE`** (the memo's PTY design) |
| `seteuid` `setegid` `setresgid` `initgroups` `getgrouplist` `getgrnam` `getspnam` `getusershell`/`setusershell`/`endusershell` `getrlimit` `setrlimit` `prctl` `syscall` `clearenv` `fexecve` `login` `logout` `logwtmp` | Unix privilege/accounting/exec plumbing: compile out under `__VMS`; v1 runs LOGINOUT on the PTY instead of switching users |

## 4. Proposed build split (the "middle route")

**GNU C 2.7.1** (has `long long`; 64-bit multiply inline and branch-free):
- libtommath, built with **`MP_32BIT`** (28-bit digits, 64-bit `mp_word`) instead of the
  memo's 16-bit digits. Fewer, larger limbs, so much faster modexp on a VAX, and the
  inner multiply is `EMUL`.
- The 21 libtomcrypt modules (SHA-256 keeps its native 64-bit length counter).

**DEC C**: all of Dropbear (core + crypto glue) and `vms/`.

What that requires (all in `vms/` or guarded by `#ifdef`, to keep merges easy):

1. **Headers seen by DEC C must not mention 64-bit types.** `tomcrypt*.h` and `tommath.h`
   declare `ulong64`/`uint64_t`/`mp_word` and some u64 APIs. Under `__DECC`: typedef the
   64-bit types as `struct { unsigned long lo, hi; }` (same 8-byte size and layout on VAX,
   so structs such as `hash_state` agree between compilers) and hide the u64-only API
   declarations. Verify with a struct-layout probe (`sizeof`/`offsetof` from both compilers).
2. **GCC modules make no C RTL calls.** Route libtomcrypt's `XMALLOC/XFREE/XMEMCPY/XMEMSET/
   XMEMCMP/XSTRCMP` and libtommath's `MP_MALLOC/MP_FREE/…` + `memcpy/memset` to small
   DEC C-compiled shims (`vms_memcpy` etc.); replace `crypt_argchk`'s
   `fprintf`/`abort` with a shim. Gate: the VAX link map must show no VAXCRTL and only the
   known gcclib arithmetic helpers.
3. **Lowercase external names** across the boundary (gcc-vms CASE_HACK).
4. **Endianness/alignment:** libtomcrypt `ENDIAN_NEUTRAL`, no `LTC_FAST` at first.

## 5. Security flags (not papered over)

- **libtommath is not constant-time.** With `MP_32BIT`, `mp_div`/`mp_mod` use 64/32 division
  (`__udivdi3`, data-dependent timing), reachable from RSA private-key operations on secret
  values (CRT reductions mod p, q). Mitigation confirmed in 2026.94's `src/rsa.c`: RSA
  signing uses **both base blinding** (`s = r^-1 · ((em)·r^e)^d mod n`) **and exponent
  blinding** (`d + b·phi(n)`). Keep both; don't "optimise" them away for VAX speed.
  DH (group14) private exponents still go through libtommath's exptmod unblinded; check
  which exptmod path is used for odd moduli and whether it branches on exponent bits.
- **Randomness is the biggest risk** (no `getrandom`, emulated timers have little jitter):
  the entropy pool and seed handling need review and testing before anything is trusted.
- Whether VAX `EMUL`/`EDIV` timing varies with operands on real hardware is unknown; the
  emulator can't tell us.

## 6. Proposed next steps (Phase 1 → 2)

1. Header boundary + struct-layout probe (GCC vs DEC C) for `hash_state`, `symmetric_key`,
   `mp_int`.
2. Build libtommath (`MP_32BIT`) and the 21 libtomcrypt modules with GCC on the VAX through
   the RTL shims; run their test vectors (AES, SHA-256, HMAC; mp_exptmod against the PC).
3. Measure DH group14 + RSA-2048 sign time on the emulator (and with `SET THROTTLE` for
   real-hardware estimates).
4. Only then start the DEC C side (`vms/` platform layer: snprintf, entropy, logging, PTY).

## 7. Phase 2 log: boundary details as built

Files (all new except two guarded header patches):

| File | Role |
| --- | --- |
| `vms/localoptions.h` | Algorithm profile; VAX-only section sets `ENDIAN_LITTLE`, `ENDIAN_32BITWORD`, `DROPBEAR_SVR_DROP_PRIVS 0` (no `setresgid`; privileges are redesigned in Phase 3) |
| `vms/config.h` | Hand-written config (no autoconf); grows in Phase 3 |
| `vms/include/stdint.h` | DEC C: DEC's `<inttypes.h>` (int64 = two-longword struct) + `VMS_NO_LONG_LONG`; GCC: real `long long` types |
| `vms/vms_gcc.h` | Forced first include for GCC modules (`/CPP_OPTIONS="-include …"`): `MP_32BIT`, `MP_NO_FILE`, libc string/memory names → `vms_*` |
| `vms/vms_rtlshim.c` | DEC C implementations of the `vms_*` shims |
| `vms/build_crypto.com` | DCL build: libtommath + libtomcrypt `SHA256` with GCC, the rest with DEC C → `DUA1:[DB.OBJ]CRYPTO.OLB` |
| `vms/stage.sh`, `vms/upload.sh` | Lay out and upload sources to `DUA1:[DB...]` |
| `vms/test/layout.c`, `crypto_test.c`, `vectors.h` | Layout probe; known-answer tests + timings (vectors from Python) |
| `libtomcrypt/src/headers/tomcrypt_cfg.h` | **Patch (+5):** `ulong64` = two-longword struct under `__DECC && __VAX` |
| `libtommath/tommath.h` | **Patch (+8):** `long long` API declarations inside `#ifndef VMS_NO_LONG_LONG` |

Heap: Dropbear already routes libtommath to `m_malloc/m_calloc/m_realloc_ltm/m_free_ltm`
(`tommath_class.h`) and libtomcrypt to `m_malloc…` and `m_burn` (`tomcrypt_custom.h`,
`zeromem.c`). These are DEC C functions (`dbmalloc.c`, `dbhelpers.c`), so GCC code calls
DEC C code, never the RTL. The test supplies stand-ins until Phase 3.

**Layout probe (`vms/test/layout.*.txt`): identical under both compilers** for every
crossing type: `ulong64`, `mp_digit`, `sha256_state` (length at 0, state at 8, curlen at
40, buf at 44), `hash_state`, `symmetric_key`, `rijndael_key`, `symmetric_CTR`,
`hmac_state`, `mp_int`, `ltc_cipher_descriptor`, `ltc_hash_descriptor`.

Two differences found, both rules now:

1. **`prng_state` differs** (DEC C 3 bytes, GCC 2 bytes). GCC 2.7.1 drops the unnamed
   union ("unnamed struct/union that defines no instances"); DEC C keeps it (informational
   `UNSTRUCTMEM`). Rule: **`prng_state` and any struct with an unnamed member must not
   cross the boundary.** (Dropbear's PRNG is DEC C-side only.)
2. **DEC C on VAX does not align struct members by default** (`ready`, a `short`, sits at
   offset 1), whereas GCC aligns naturally. The crossing structs agree only because their
   fields are already naturally aligned. Rule: **every new crossing struct goes through the
   layout probe**; if one ever differs, compile the DEC C side with `/MEMBER_ALIGNMENT`
   for that module rather than reordering library structs.

External names: DEC C truncates names over 31 characters (`%CC-W-LONGEXTERN`). Only
`mp_montgomery_calc_normalization` is affected, and it's called only inside libtommath
(GCC↔GCC), so nothing crossing the boundary is affected.

## 8. Phase 2 results (2026-12-02)

**Crypto build works: 18/18 known-answer tests pass on the VAX** (`vms/test/crypto_test.vax.txt`,
same vectors as the PC): SHA-256 (incl. multi-block / 64-bit length), HMAC-SHA256 RFC 4231,
AES-128 FIPS-197, AES-128-CTR SP 800-38A, base64, `mp_div` 4090/2048-bit, and `mp_exptmod`
for DH (mod p14) and RSA shapes (mod p14 and mod a random odd 2048-bit n, Montgomery path).

`CRYPTO.OLB`: 116 modules: 94 libtommath (GCC), 20 libtomcrypt (DEC C), `sha256` (GCC),
`vms_rtlshim` (DEC C). Full build ≈ 6 min on the emulator.

### Build rules learned on the VAX (all encoded in `vms/build_crypto.com`)

1. **DCL limits.** gcc-vms is a foreign command: each command element ≤ 255 chars
   (`%DCL-W-TKNOVF`), and the whole command line is small (`%CLI-W-BUFOVF`). Compile from
   the source directory with bare names, space-separated abbreviated qualifiers,
   `/OBJ=[-.OBJ]`.
2. **One include directory.** GCC's preprocessor can't use search-list logicals for `-I`,
   so every header is also staged in `[DB.INC]`, used by both compilers.
3. **Global data model.** gcc-vms emits global data as an **overlaid global psect named
   after the variable** (VAX C model), not as a symbol. DEC C must use
   **`/EXTERN_MODEL=COMMON_BLOCK`** to match. (`STRICT_REFDEF` fails: DEC C then wants a
   symbol GCC never defines.)
4. **Link every crypto object explicitly** (`CRYPTO.OPT/OPTIONS`, generated by the build).
   The linker pulls library modules only for symbols, never psects, so a module referenced
   only through its data (`AES_DESC`, `SHA256_DESC`, libtommath's radix/prime tables) is
   silently omitted and its data reads as zeros. That's how the first test run failed:
   null descriptor, then ACCVIO. libtomcrypt's `LTC_ARGCHK` caught it first.
5. Remaining link warnings: `%LINK-W-MULPSC` (conflicting attributes) for `SHA256_DESC` and
   `LTM_PRIME_TAB`: GCC makes `const` data psects NOWRT, DEC C's references say WRT.
   Data is correct; to tidy later, e.g. with a linker `PSECT_ATTR=…,NOWRT` option.
6. Overlaid psects mean two unrelated globals with the same name share storage silently
   (FORTRAN COMMON semantics). Keep global names unique (Dropbear already prefixes).
7. Long external names: DEC C truncates at 31; only `mp_montgomery_calc_normalization`
   (GCC↔GCC) is affected.

### Performance on the emulator (SIMH at ~17.5 M VAX instructions/s)

| Operation | Time |
| --- | --- |
| `mp_exptmod` 2048-bit modulus, 2046-bit exponent (DH, mod p14) | 36–42 s |
| `mp_exptmod` 2048-bit, 2112-bit exponent, mod p14 | 34.5 s |
| `mp_exptmod` 2048-bit, 2112-bit exponent, random odd n (Montgomery; RSA sign with exponent blinding) | 33.4 s |
| AES-128-CTR | ~125 KiB/s |
| SHA-256 | ~194 KiB/s |

**A server handshake as Dropbear does it today needs ≈ 3 such exponentiations ≈ 105 s on
the emulator.** A real MicroVAX 3900 (≈3.8 VUPs, roughly 2–4 M instructions/s) is
perhaps 5–9× slower: roughly 9–16 minutes. Bulk data (~75 KiB/s with AES-CTR + HMAC) is fine
for interactive use. **Public-key performance must improve before this is usable.**

### Options to speed up the handshake (for Charles to decide)

| Option | Expected gain | Notes |
| --- | --- | --- |
| DH private exponent of 2×security bits (e.g. 512 bits) instead of full `q` (2046 bits) | ~4× on both DH ops | Standard practice (RFC 3526 §8 suggests ≥ 2× strength, i.e. ≥ 224 bits for group 14). Small VMS-only change in `kex-dh.c`. Security argument needs care: short exponents with safe primes are fine; document it. |
| RSA signing with CRT (two 1024-bit exponentiations) | ~3–4× on the RSA op | Change in `rsa.c`; keep base blinding, adapt exponent blinding per prime; verify the signature before sending (fault-attack hygiene). |
| MACRO-32 inner loop (comba multiply with `EMUL`/`ADWC`) | maybe 2–3× on all bignum ops | What the memo anticipated; inspect GCC's code first. |
| Exponentiation window / Karatsuba (Dropbear disables Karatsuba/Toom) | small–moderate | Measure. |

With the first two, a handshake would be roughly 2 × 9 s + 10 s ≈ 30 s on the emulator
(≈ 3–5 min on real hardware); MACRO-32 would help further.

## 9. Speed-ups 1 & 2: implemented and measured (2026-12-02)

**Code changes** (branch `vms`, not yet committed):

- `src/default_options.h`: two new options, both off by default (0) so the Linux/normal
  build is unaffected.
  - `DROPBEAR_DH_PRIV_BITS` (default 0 = Dropbear's normal full-size exponent).
  - `DROPBEAR_RSA_CRT` (default 0 = Dropbear's normal single-exponent blinded signing).
- `src/kex-dh.c`: when `DROPBEAR_DH_PRIV_BITS > 0`, the private exponent is drawn from
  `(0, min(2^bits, dh_q))` instead of `(0, dh_q)`. Falls back to the full range if the
  configured bit count is somehow larger than `dh_q` (can't happen for the shipped groups,
  but kept safe). Pure VMS-side option; the wire protocol is unaffected (RFC 4253 doesn't
  constrain the exponent's size, only the public value's).
- `src/rsa.c`: new `rsa_crt_sign()`, used when `DROPBEAR_RSA_CRT` is on and the key has
  both `p` and `q`. Keeps **both** of Dropbear's existing countermeasures: base blinding
  (`em' = em * r^e`) and per-prime exponent blinding (`dp' = dp + b*(p-1)`, `dq' = dq +
  b*(q-1)`, `b < 2^64`, independent per prime). Combines the two CRT halves with Garner's
  formula, unblinds, then **verifies `s^e mod n == em` before returning** — a transient
  fault in either half-exponentiation produces a value that fails this check and is never
  released (the classic CRT-RSA fault attack recovers a factor of `n` from exactly the kind
  of bad signature this check catches). Falls back to the existing single-exponent path if
  `p`/`q` are absent.
- `vms/localoptions.h`: sets `DROPBEAR_DH_PRIV_BITS 512` (≥ 2x RFC 3526 §8's guidance of
  ~224 bits for group14, with margin) and `DROPBEAR_RSA_CRT 1`.

**Correctness, on Linux (build-linux, stock OpenSSH 9.6p1 client, no `-o` overrides):**
20/20 consecutive logins succeeded, each a fresh handshake (fresh DH exponent, fresh
blinding and fault-check in `rsa_crt_sign()`). `nm` confirms both new code paths are
compiled in (`kex-dh.o` references `mp_2expt`; `rsa.o` references `mp_submod`/`mp_invmod`
for Garner).

**Correctness and timing on the VAX** (`vms/test/speed_test.c`, mirrors `rsa_crt_sign()`
and the DH change exactly, against a real RSA-2048 key and RFC 3526 group14; expected
values from Python): all checks pass, **including the fault-check line itself**.

| Step | Time on emulator |
| --- | --- |
| DH, 512-bit exponent (was 36–42s) | **9.7 s** |
| RSA base blinding (`r^e mod n`) | 1.5 s |
| RSA exponent setup (mod, blind) | 0.04 s |
| RSA half-exponentiation mod p (1024-bit modulus, ~1088-bit exponent) | 5.1 s |
| RSA half-exponentiation mod q | 5.2 s |
| Garner + unblind | 0.14 s |
| Fault-check verify (`s^e mod n`) | 0.34 s |
| **RSA-CRT sign total** (was 33–35s) | **12.4 s** |
| **Estimated handshake public-key work** (2×DH + 1×RSA sign) | **≈ 32 s** (was ≈ 105 s) |

A real MicroVAX 3900 (~5–9x slower than the emulator here) would be in the rough range of
2.5–5 minutes for the handshake's public-key work — much more tolerable, though still slow
by modern standards. `vms/test/speed_test.vax.txt` has the full run.

**Security note for Charles:** the 512-bit DH exponent and the CRT fault-check are both
choices with a security/performance tradeoff that a reviewer should look at before this
goes anywhere near production use, even hobbyist-production. They look sound to me, but
"looks sound to an LLM" isn't the bar for crypto code.

**Not yet done:** wiring `rsa_crt_sign()`'s actual blinding random values to Dropbear's
`gen_random_mpint()` (the standalone speed_test uses fixed constants to avoid needing the
full entropy pool before Phase 3) — already done correctly in the real `rsa.c` patch, just
not exercised end-to-end in a running dropbear server on the VAX yet (that needs the full
Phase 3 platform layer). The Linux build does exercise it for real: 20/20 logins above.

## 10. Speed-up 3 (MACRO-32 inner loop): initial exploration

Not started. Before writing MACRO-32:

1. Get GCC's generated assembly for libtommath's hot paths on the VAX build
   (`/MACHINE_CODE`) for `s_mp_mul_digs`/`s_mp_sqr` (the O(n²) inner loops that dominate
   exptmod time) with `MP_32BIT` digits, and compare against the hand-rolled `EMUL`+`ADWC`
   sequence already confirmed efficient for the 64-bit ops probe (`probes/longlong/
   ops64.gcc271.s`).
2. If GCC's comba/inner-product loop is already near-optimal (plausible: it's a tight
   `EMUL`/`ADDL2`/`ADWC` sequence with no function-call overhead, similar to what MACRO-32
   would hand-write), the gain from hand MACRO-32 may be small compared to the ~3-4x already
   captured by CRT and the short exponent. If GCC introduces avoidable overhead (bounds
   checks, non-unrolled loops, spills), there's room.
3. Decide only after (1)-(2) whether a hand-written MACRO-32 `s_mp_mul_digs`/`s_mp_sqr`
   (linked in ahead of the GCC versions) is worth the effort, given 1+2 already bring the
   handshake to a tolerable ~30s/~3-5min range.

**Done (2026-12-02):** pulled `/MACHINE_CODE` for `s_mp_mul_digs_fast` and `s_mp_sqr_fast`
(the comba routines actually used at our sizes; `vms/test/mulfast.gcc271.s`,
`sqrfast.gcc271.s`). Both have the same inner-loop shape. For each digit pair, GCC emits:

```
emul   a,b,#0,r0        ; signed 32x32->64 into r0:r1
rotl   #1,a,r7 / bicl2 #-2,r7 / addl2 r3,r7   \
rotl   #1,b,r4 / bicl2 #-2,r4 / addl2 r1,r4    > unsigned-product correction
mull2  a,r4 / addl2 r4,r6                     /  (add b if a's top bit set,
mull2  b,r7 / addl2 r7,r6                     \  add a if b's top bit set)
addl2  r5,accum_lo / adwc r6,accum_hi
```

That correction turns VAX's *signed* 32x32→64 `EMUL` into an *unsigned* one — needed in
general, since `mp_digit` is declared `uint32_t`. **But this build's libtommath uses
`MP_28BIT`** (confirmed: `crypto_test.vax.txt` prints `MP_DIGIT_BIT=28`) — every digit is
provably `< 2^28`, so bit 31 is always 0, the correction terms are always zero, and plain
signed `EMUL` already gives the right 64-bit product (max `2^56`, far inside signed-63-bit
range). GCC can't know that invariant from the C source (`mp_digit` is just `uint32_t`), so
it pays for a correction that never does anything: **~11 instructions per inner-loop digit
pair where 3 suffice** (`EMUL`; `ADDL2` into the low accumulator; `ADWC` into the high one).

**Recommendation: worth doing, as a followup, not blocking.** A hand-written MACRO-32
replacement for `s_mp_mul_digs_fast`/`s_mp_sqr_fast`'s inner loop, built on the
`MP_28BIT`-is-safe invariant, should cut that loop to roughly a third of its instructions.
The full routine also has indexing, bounds and carry-store overhead that doesn't shrink,
so the realistic gain on `mp_exptmod` as a whole is probably **1.5-2.5x**, not 3.5x — still
worthwhile on top of the ~3.3x already measured from speed-ups 1+2, but with more risk
(hand-written MACRO-32 touching every multiply/square in every signature and key exchange)
for a smaller, less certain return. Options, in order of how I'd sequence them:

1. Ship speed-ups 1+2 (≈32s emulator / ≈3-5min real-hardware handshake) and move on to
   Phase 3 (the VMS platform layer), coming back to MACRO-32 only if real-hardware timing
   (once available) still feels too slow.
2. Do the MACRO-32 work now, which needs: the routine written, a differential test against
   libtommath's C version across many digit counts (not just the sizes exercised here),
   and re-running `crypto_test.c`'s full exptmod checks plus the speed test.

Awaiting Charles's call on which.

## 11. Phase 3: snprintf/vsnprintf - done and verified (2026-12-02)

`vms/vms_snprintf.c`: scoped to the conversions Dropbear's src/*.c actually passes through
vsnprintf (grepped across the tree): flags `- + space 0 #`, numeric width/precision
(no `*`), length modifiers `l`/`ll`, conversions `d i u o x X c s p %`. No floating point
and no `*` width/precision - Dropbear's only use of either is inside `fprintf(stderr,...)`
in the `TRACE()` macro, which compiles to nothing when `DEBUG_TRACE` is 0
(`vms/localoptions.h`'s setting).

**Two real bugs caught before they ever reached the VAX, by testing in stages on the PC
first:**
1. The file checked `#ifdef VMS_NO_LONG_LONG` *before* `#include`-ing the header that
   defines that macro - always took the wrong branch. Caught by compiling the file with a
   DEC-C-like stand-in header on the PC (passing the macro via `-D` on the command line
   masked this, so the bug only showed up once the macro had to come from the header
   itself, the way it really will on the VAX).
2. Assumed DEC C's `int64_t` (for the `%lld`/`%llu`/`%llx` path) had fields `lo`/`hi`. The
   real type, pulled from `SYS$LIBRARY:DECC$RTLDEF.TLB(INTTYPES)`, is
   `struct { int __p1, __p2; }` - its own header comment calls it "just a placeholder until
   the C9X work is done". Fixed to use the real field names, treating `__p1` as the low
   32 bits and `__p2` as the high 32 bits (declaration order, matching the same low-word-
   first convention already used and verified for `tomcrypt_cfg.h`'s VAX `ulong64`).

**Verified correct, in three stages:**
- Against the host's real `snprintf` (glibc), for every conversion Dropbear uses.
- The DEC-C-specific two-word-struct arithmetic (negation, hi/lo split, carry across the
  32-bit boundary), tested in isolation against a stand-in struct matching DEC C's real
  layout, before ever touching the VAX.
- **On the real VAX, with real DEC C** (`vms/test/snprintf_test.c`, compiled and linked
  against `DUA1:[DB.OBJ]VMS_SNPRINTF.OBJ`): all 35 cases pass
  (`vms/test/snprintf_test.vax.txt`), including the `%lld`/`%llu`/`%llx` cases exercising
  DEC C's actual `int64_t` struct end to end.

**Scope finding, while tracing where `%lld` is used:** grepped every literal `long long`
declaration in Dropbear's own source. All of them are in files this build already excludes
entirely (`curve25519.c`, `sntrup761.c`/`sntrup761_compat.h` - both disabled in
`vms/localoptions.h`; `scp.c`/`progressmeter.c` - a separate `PROGRAMS` target, not linked
into the `dropbear` server) or inside `TRACE2()`, which also compiles to nothing by
default. **So nothing in the real server build currently constructs a 64-bit value to format
at all** - the `%lld` path in `vms_snprintf.c` is verified correct and ready, but not yet
exercised by live server code. Worth knowing if `DEBUG_TRACE` or SFTP/SCP support is ever
turned on later.

Next in Phase 3: the entropy pool (security-critical - `getrandom` is one of the 36 missing
RTL functions), then exploring the PTY/process model (the memo's "hard part").

## 12. Phase 3: entropy pool - design (in progress, 2026-12-02)

**The hard constraint that shapes this:** Dropbear runs in `INETD_MODE` (one fresh VMS
process per SSH connection, no `fork()`). `seedrandom()` runs exactly once per connection,
in a brand-new process, with no long-lived daemon to carry state in memory between
connections. Linux's `/dev/urandom` is a kernel-maintained CSPRNG, so Dropbear's own
`write_urandom()` (feeding its pool back in "in case this is running from inetd") only ever
*adds* to an already-good pool - it doesn't matter if that feedback is weak. **VMS has no
such kernel-maintained pool. On VMS, the persisted seed file *is* the entire inter-connection
state.** That makes its handling the most security-critical part of this feature, more so
than exactly which jitter sources get mixed in.

**Seed file handling (designed, not yet implemented):**
1. **Read-then-immediately-rewrite**, before using the pool for anything else. Read the old
   seed, mix it into `hashpool` (via Dropbear's own `addrandom()` - no new mixing code
   needed), then immediately write a *new* set of bytes (drawn from the now-updated pool via
   `genrandom()`) back to the file, before the connection does anything security-relevant.
   This is the standard seed-file rotation pattern (systemd's `random-seed`, FreeBSD's
   `/entropy`): even if a second connection's process reads the file before the first
   process's rewrite completes, each still mixes in distinct VMS-side jitter on top, and
   neither process's later output can be reconstructed from the old seed alone once it's
   been rewritten.
2. **Exclusive access for the whole read-mix-rewrite step.** Two inetd-spawned connections
   arriving close together must not both read the same bytes and then both derive their
   "new" state independently from identical material. Open the seed file DENYING all other
   access (RMS `SHR=` / DEC C open flags) for the duration of the critical section; a second
   connection that can't get the lock immediately waits briefly, not skips the step.
3. **First-run requirement, stated plainly, not papered over:** on first use there is no
   seed file, and VMS-side jitter alone (see below) is the only entropy this process has.
   The install step MUST pre-seed this file with real entropy **from the host** (the PC,
   which has a real OS CSPRNG) before the server is ever exposed to a network. `vaxctl`
   is the natural place to do this (e.g. `vaxctl put` of a host-generated seed file during
   setup) - a TODO for the harness once this lands. The code will refuse to start (hard
   error, not a warning) if no seed file is present, rather than silently running on
   VMS-jitter-only entropy from a cold start.
4. **File protection:** owner (SYSTEM) read/write only, no group/world access - it is as
   sensitive as a host key.

**On-VAX jitter sources - `$GETTIM` confirmed working, `LIB$GETJPI` still being verified:**
- **`SYS$GETTIM`** (current absolute time, 100ns units, a system quadword): confirmed
  callable from DEC C and returns genuinely changing low-order bits between calls
  (`probes_entropy/entropy_probe.c`, run on the VAX). This is a real, fine-grained,
  always-available timer source, independent of whether `LIB$GETJPI` pans out.
- **`LIB$GETJPI`** (process stats: CPU time, I/O counts, page faults - the memo's other
  suggested source): first attempt failed at runtime with `%LIB-F-WRONUMARG, wrong number
  of arguments` - my hand-written prototype guessed the wrong argument count/mechanism.
  Looking up the authoritative signature before trying again, rather than guessing twice.
- **`$GETSYI` (system-wide stats):** likely low value here specifically - this is a
  single-user hobby VAX, not a shared multi-user system, so there's little of the
  unpredictable *other-user* activity that made `$GETSYI`-style counters a meaningful
  entropy source on the timesharing systems this design pattern comes from. Flagging this
  honestly rather than claiming it as a strong source: on an otherwise-idle emulated VAX,
  the real security work is being done by the seed file (ultimately host-sourced), not by
  anything collected locally. Local jitter sources are a defense-in-depth addition on top
  of that, not the primary guarantee.

Next: resolve the `LIB$GETJPI` calling sequence (or drop it in favour of `$GETTIM` jitter
alone, collected across a short loop of real work, if it turns out not to be worth the
complexity), then implement `vms/vms_random.c` and wire the minimal `#ifdef __VMS` into
`src/dbrandom.c`'s `seedrandom()`/`write_urandom()`.

## 13. Phase 3: PTY/process model - feasibility confirmed (2026-12-02)

**Status: design confirmed feasible and concrete; not yet implemented.** This was the
memo's own "hard part" (estimated 4-6 weekends). This session's scope was to resolve
whether it's feasible at all and find the real API, not to build it.

**Do not copy `SYS$COMMON:[SYSHLP.EXAMPLES]LOGGER.C` into this port, or commit it anywhere.**
It carries a 1989 Digital Equipment Corporation copyright with an explicit
"may not be provided or otherwise made available to any other person" notice - the same
category of restriction as the VMS OS media itself. It was read on the VAX for reference
only; everything below is this port's own description of the technique, not DEC's code.

### The real mechanism (confirmed on this VMS 7.3 VAX install)

VMS pseudo-terminals are **not** created via `SYS$ASSIGN`/`SYS$CREATE` to a device name, and
`PTD$CREATE` is a real routine, not the memo's guess at a name - but it's one of a small
*facility* of `PTD$` routines (not a single call), exported by a real, present, linkable
shareable image:

- **`PTD$SERVICES_SHR`** confirmed present as a universal-symbol stub in
  `SYS$LIBRARY:IMAGELIB.OLB` - this facility is actually installed on this system, not
  theoretical.
- **`SYS$LIBRARY:SYS$STARLET_C.TLB(PTDDEF)`** (already extracted, see section 12's sibling
  work) defines the AST event-type constants (`PTD$C_SEND_XON`, `PTD$C_SEND_BELL`,
  `PTD$C_CHAR_CHANGED`, etc.) used with `PTD$SET_EVENT_NOTIFICATION`.
- **A real device, `FTA0:`, already exists** on this system (`SHOW DEVICE FT`: a "Terminal"
  device, record-oriented, currently offline/`NOAVAILABLE`). It's a static placeholder,
  not something `SET DEVICE/AVAILABLE` brings up directly - pseudo-terminals are allocated
  dynamically by `PTD$CREATE` itself, not pre-activated by DCL.

**The call sequence** (routine names, argument counts and the overall shape confirmed by
reading the real example's call sites; exact argument meanings still need the I/O User's
Reference Manual before coding, the same way `LIB$GETJPI`'s exact signature needed the RTL
manual in section 12):

1. **`PTD$CREATE`** - creates a pseudo-terminal pair, returns a channel (`ft_chan`) to the
   *master* side. Called with 8 arguments in the example (channel-out, an optional PID-like
   arg, a starting-characteristics buffer + its length, three more arguments, and a
   caller-supplied buffer-allocation callback address) - the exact per-argument meaning of
   several of these still needs the reference manual.
2. **`SYS$GETDVIW(chan=ft_chan, item=DVI$_DEVNAM, ...)`** - **this is the key piece that
   resolves "how does the slave side get connected to LOGINOUT"**: it reads back the name
   of the *slave* terminal device VMS paired with the pty (a `_TXAn:`-style name,
   confirmed via the standard `DVI$_DEVNAM` item code, same family already used elsewhere
   in this project). This was the missing link going in.
3. **`$CREPRC`** (standard, heavily documented VMS system service, not part of the PTD$
   facility, much lower risk than 1-2) - creates the LOGINOUT process with its
   `SYS$INPUT`/`SYS$OUTPUT` assigned to that slave device name. LOGINOUT then runs its
   normal VMS login sequence (`Username:`/`Password:`) on it - exactly the memo's planned
   "double login" (SSH pubkey auth, then the normal VMS prompt), with no special-casing
   needed on the VMS side at all.
4. **Master-side I/O**: `PTD$READ`/`PTD$WRITE`, each taking an **AST completion routine**
   address (asynchronous, not synchronous read/write). **This sidesteps one of the memo's
   own "assumptions to verify first" entirely**: whether DEC C's `select()` works on
   terminal devices no longer matters for the pty side, because the idiomatic VMS pattern
   for pty I/O was never `select()` - it's QIO+AST, the same family the memo's
   "asynchronous QIOs with ASTs ... waking `select()` through a loopback socket" design
   already anticipated for the terminal side. `select()` is still needed, and still
   unquestioned, for the TCP socket side.
5. **`PTD$SET_EVENT_NOTIFICATION`** (flow-control/char-change ASTs), **`PTD$CANCEL`**,
   **`PTD$DELETE`** round out lifecycle and control.

### What's still open before implementation

- Exact argument-by-argument meaning of `PTD$CREATE` (8 args; only the shape is confirmed,
  not each one's semantics) and of `PTD$READ`/`PTD$WRITE`'s AST completion contract - needs
  the OpenVMS I/O User's Reference Manual (the same kind of authoritative source that
  resolved `LIB$GETJPI` in section 12), not another read of the example.
- Window size handling (`IO$_SETMODE` with window dimensions) - not yet looked at.
- Whether `$CREPRC`'s privilege requirements are compatible with running Dropbear
  unprivileged vs needing elevated privileges to create arbitrary-user processes (v1, per
  the memo, accepts the double-login rather than switching identity directly, which should
  keep this simpler - not yet checked against `$CREPRC`'s actual privilege-check rules).
- The self-pipe/loopback-socket trick for waking a `select()` loop that's waiting on the
  TCP socket when a pty AST fires (or vice versa) - architecturally straightforward, not
  yet built.

Recommended next step when this phase starts for real: get the OpenVMS I/O User's
Reference Manual's `PTD$CREATE`/`PTD$READ`/`PTD$WRITE` sections (RTL-style per-language
calling sequence, the same kind of page that resolved `LIB$GETJPI`), then write and test a
minimal "create a pty, run `LOGINOUT` on it, type a VMS command through the master side"
probe before anything SSH-shaped.

## 14. Phase 3: PTY/process model - core mechanism PROVEN end to end (2026-12-02)

**Status: working, on the real VAX.** This is the memo's "hard part" (~4-6 weekends
estimated). `probes_pty/pty_probe.c` creates a pseudo-terminal, discovers its slave
device name, spawns a real `LOGINOUT` on that device, and reads `LOGINOUT`'s actual
output back through the pty's master side - and it works:

```
PTD$CREATE status=%X00000001 ft_chan=208
SYS$GETDVIW status=%X00000001 devnam='_FTA3:'
SYS$CREPRC status=%X00000001 pid=%X000002FF
read 1: ... data=[ Welcome to OpenVMS (TM) VAX Operating System, Version V7.3    ]
read 3: ... data=[Username: ]
```

That is a real OpenVMS login prompt, generated by a real `LOGINOUT` process, delivered
through a pseudo-terminal this program created, with none of it faked or simulated.
Confirming this end-to-end mechanism works was the single biggest open risk in the whole
port; it's resolved.

### Argument semantics: resolved via the OpenVMS I/O User's Reference Manual

`PTD$CREATE`/`PTD$READ`/`PTD$WRITE`/`PTD$DELETE`/`PTD$CANCEL`/`PTD$SET_EVENT_NOTIFICATION`'s
exact FORMAT lines and per-argument usage/type/access/mechanism came from Appendix D of
the OpenVMS I/O User's Reference Manual (fetched from a third-party mirror of HP's
official manual; the fetching tool summarizes rather than always returning raw HTML, so
treat the prose descriptions as faithful paraphrase and the FORMAT lines/argument tables
as closer to verbatim - re-fetch the primary source before quoting it precisely elsewhere).
One concrete discrepancy worth flagging: the manual's field table lists `PTD$CREATE`'s
`chan` argument as "mechanism: by value", but the real, working example
(`SYS$COMMON:[SYSHLP.EXAMPLES]LOGGER.C`, DEC-copyrighted 1989, read for the technique only
- see section 13) passes `&ft_chan`, i.e. by reference, and that's what actually works.
Trust working example code over a manual field table when they disagree on a mechanical
detail like this.

- **`PTD$CREATE(&chan, acmode, charbuff, bufflen, astadr, astprm, ast_acmode, inadr)`**
  (8 args). `inadr` is **required, not optional**: the address of a 2-longword array
  giving the page-aligned start/end virtual address range that every later
  `PTD$READ`/`PTD$WRITE` buffer must fall inside, or `SS$_ACCVIO` results. VAX pages are
  512 bytes. `0` is fine for every other optional argument (no custom characteristics, no
  disconnect-notification AST). Creates a device named `FTAn:` (confirmed:
  this session got `_FTA1:`, `_FTA2:`, `_FTA3:` across three runs, auto-incrementing).
- **`SYS$GETDVIW(efn, chan, devnam_desc, itmlst, iosb, astadr, astprm, nullarg)`** with
  item code `DVI$_DEVNAM` (= 32, confirmed from `SYS$LIBRARY:SYS$STARLET_C.TLB(DVIDEF)`) on
  the master channel discovers the paired slave device name. Standard, unremarkable usage.
- **`SYS$CREPRC(&pid, &image_desc, &input_desc, &output_desc, error, prvadr, quota,
  &procnam_desc, uic, prio, itmlst, flags)`** (12 args, standard/well-documented): `image`
  = `"SYS$SYSTEM:LOGINOUT.EXE"`; `input`/`output` = the slave device name discovered above
  (redirecting `LOGINOUT`'s `SYS$INPUT`/`SYS$OUTPUT` to the pty - this is the whole trick);
  `procnam` is **required** for a detached process (auto-naming only works for
  subprocesses); `flags` = `PRC$M_DETACH | PRC$M_INTER`. Zero/omit the rest for a first
  cut; `uic` doesn't need to be anything special here, since `LOGINOUT` re-establishes the
  real identity itself once a username/password is validated.
- **`PTD$READW(efn, chan, astadr, astprm, readbuf, readbuf_len)`** (6 args; `PTD$READ` is
  identical but asynchronous - needed for the real implementation, `PTD$READW` was used
  here because it's simpler for a first probe). `readbuf` **must point inside the `inadr`
  range from `PTD$CREATE`** - a separate stack buffer gives `SS$_ACCVIO` (hit and fixed in
  this session: the probe's first version used a plain stack array and failed exactly this
  way; pointing `readbuf` into the same registered region fixed it). The first 4 bytes of
  `readbuf` are an embedded IOSB (status word + count word); actual data starts at
  `readbuf + 4`. One `PTD$READ[W]` call returns one chunk, not the whole banner - loop
  until the prompt you're looking for appears (`probes_pty/pty_probe.c` loops 15 times).
- **`PTD$DELETE(chan)`**: tears down the pty. Confirmed this also disconnects/terminates
  the `LOGINOUT` process that was using it as its controlling terminal - no manual process
  cleanup needed (checked `SHOW SYSTEM` after each run: no leftover `LOGINOUT` processes).

### What's still open before this is the real implementation

- **Asynchronous I/O**: the probe uses `PTD$READW` (synchronous/blocking). The real
  implementation needs `PTD$READ`/`PTD$WRITE` with AST completion (per section 13's design,
  this is what lets the pty side avoid `select()`'s uncertain behaviour on terminal
  devices entirely) - the AST routine's signature/parameter-passing convention is already
  documented (receives `astprm` as its one argument, standard VMS convention) but not yet
  exercised.
- **Writing to the pty** (sending the SSH channel's data as the user's "typed" input) is
  untested - only `PTD$READW` was exercised here. `PTD$WRITE`'s own example usage in
  `LOGGER.C` was confusingly entangled with an "echo" feature not relevant to this port
  (see section 13); the manual's plain `PTD$WRITE(chan, astadr, astprm, wrtbuf, wrtbuf_len,
  echobuf, echobuf_len)` form (passing 0 for the two trailing optional echo arguments)
  should be the right starting point, by analogy with how `PTD$READW`'s shape turned out
  to match the manual once the buffer-range bug was fixed.
- **Window size** (`IO$_SETMODE` with terminal dimensions) - not yet looked at.
- **The self-pipe/loopback-socket trick** for a `select()` loop on the TCP socket to also
  notice pty-side ASTs firing - architecturally understood (per the memo), not yet built.
- **Integrating this into Dropbear's actual session code** (replacing whatever currently
  starts a local shell) is unstarted; this section is only the standalone mechanism proof.

## 15. Phase 3: async PTD$READ/WRITE with AST chaining - PROVEN (2026-12-02)

**Status: working, on the real VAX.** `probes_pty/pty_probe2.c` replaces section 14's
blocking `PTD$READW` with the real design: asynchronous `PTD$READ`, an AST completion
routine that inspects each chunk and re-queues the next read (AST chaining - the pattern
a real event-driven server needs, since one `PTD$READ` call returns one chunk, not the
whole banner), and - newly tested - `PTD$WRITE` to send input back into the pty.
`SYS$HIBER`/`SYS$WAKE` (the same pattern used in `LOGGER.C`, read for technique only - see
section 13) let `main()` sleep between AST deliveries instead of busy-polling.

**Ground rule respected by design, not just by luck:** this project never types, reads or
sets VMS passwords (`CLAUDE.md`). The probe sends only the username (`SYSTEM`, not a
secret) once it sees the `Username:` prompt, and the moment `Password:` appears in a
later chunk, it stops cleanly - no further read, no write, no attempt to go further -
exactly where `vaxctl` itself always stops. Real transcript from this session:

```
read_ast: data=[ Welcome to OpenVMS (TM) VAX Operating System, Version V7.3    ]
read_ast: data=[Username: ]
read_ast: saw Username: prompt - sending username via PTD$WRITE
read_ast: PTD$WRITE queue status=%X00000001
read_ast: data=[EM
]                                          <- terminal echo of "SYSTEM" (tail of it)
read_ast: data=[Password: ]
read_ast: saw Password: prompt - stopping here (ground rule: never type/read/set VMS passwords)
RESULT: stopped cleanly at/after the Password: boundary, as intended
```

Confirmed again (as in section 14): `PTD$DELETE` cleanly tears down the spawned
`LOGINOUT` - `SHOW SYSTEM` after the run shows no leftover process.

**`PTD$WRITE`'s real shape, confirmed working:**
`PTD$WRITE(chan, astadr, astprm, wrtbuf, wrtbuf_len, echobuf, echobuf_len)` - 7 args, with
`astadr=0` for a fire-and-forget write (no completion notification needed) and
`echobuf`/`echobuf_len=0,0` to skip the "echo capture" feature `LOGGER.C`'s own usage was
built around (see section 13 - that feature isn't relevant to this port; a plain write
with no echo capture is simpler and is what worked here). `wrtbuf` has the same
page-aligned `inadr`-range constraint as `PTD$READ`'s buffer.

**Design pattern confirmed workable for the real session code:** one static read buffer,
reused across chained `PTD$READ` calls (safe: VMS doesn't deliver a same-access-mode AST
while another of the same mode is still executing, so there's no reentrancy hazard between
one `read_ast` invocation queuing a write/next-read and a subsequent AST firing). A real
implementation would replace the simple string-matching test logic with feeding each
chunk into Dropbear's own SSH channel-write path, and replace `SYS$HIBER`/`SYS$WAKE` with
the self-pipe/loopback-socket trick so a single `select()` loop notices both TCP-socket
and pty-AST activity (still not built - see below).

### What's still open (updated from section 14)

- **Window size** (`IO$_SETMODE` with terminal dimensions) - not yet looked at.
- ~~The self-pipe/loopback-socket trick~~ - **done, see section 16.**
- **Integrating this into Dropbear's actual session code** (replacing whatever currently
  starts a local shell with this pty-plus-`LOGINOUT` mechanism) is unstarted.
- Only tested with a single pending read in flight at a time; real session code will also
  need to think about what happens to a queued read/write if the pty is torn down (e.g. the
  SSH channel closes) while one is still outstanding - `PTD$CANCEL` exists for this
  (section 13) but hasn't been exercised.

## 16. Phase 3: self-pipe/loopback-socket trick for select() - PROVEN (2026-12-02)

**Status: working, on the real VAX.** `probes_pty/pty_probe3.c` extends section 15's
AST-chaining mechanism with the piece Dropbear's real event loop actually needs: a way for
a single `select()` call - the one already watching the SSH TCP socket - to also notice
when a pty-side AST has fired, since AST delivery and `select()`'s fd-readiness model are
otherwise unrelated mechanisms.

**Mechanism:** DEC C's RTL on VMS 7.3 has no `socketpair()`/`AF_UNIX` (confirmed earlier
via `probes/rtl/present.txt`), so the "pipe" is a loopback TCP socket pair this process
makes to itself: bind a listening socket to `127.0.0.1:0` (ephemeral port), connect a
second socket to it, accept - now `write_fd`/`read_fd` are a connected pair exactly like a
Unix pipe's two ends. `read_ast()` (otherwise unchanged from section 15's `pty_probe2.c`)
writes one byte to `write_fd` after its normal processing, in every path including the
`Password:` stop. `main()`'s wait loop changed from `SYS$HIBER()`/`SYS$WAKE()` to a real
`select()` on `read_fd`, draining whatever arrived and checking `stopped` each time it
returns.

**Confirmed, timed, from a real run (`RUN PTY3` output, full transcript in session log):**

```
PTD$CREATE status=%X00000001 ft_chan=240
SYS$GETDVIW status=%X00000001 devnam='_FTA5:'
SYS$CREPRC status=%X00000001 pid=%X00000306
read_ast: ... data=[ Welcome to OpenVMS (TM) VAX Operating System, Version V7.3    ]
read_ast: wrote 1 byte(s) to self-pipe
read_ast: ... data=[Username: ]
read_ast: sent username
read_ast: ... data=[Password: ]
read_ast: saw Password: prompt - stopping (ground rule)
read_ast: wrote 1 byte(s) to self-pipe
select() #1 returned 1 after 0 s (readfds set=1)
  drained 1 byte(s) from self-pipe
select() #3 returned 1 after 0 s (readfds set=1)
  drained 3 byte(s) from self-pipe
RESULT: 3 select() wakeups observed; stopped=1
```

`select()` returned immediately (0s, not the 15s timeout) every time the AST fired,
including coalesced cases (bytes from two ASTs drained in one wakeup - expected and fine,
since the self-pipe only needs to signal "something happened", not count events). Ground
rule held: stopped the instant `Password:` appeared, same as every prior probe. `SHOW
SYSTEM` after the run showed no leftover `LOGINOUT` process, same clean teardown as
sections 14-15.

**DCL quirk found and worked around - multi-line input via `vaxctl run`:** `LINK`ing
against a shareable image (`SYS$LIBRARY:PTD$SERVICES_SHR.EXE`) needs `/SHARE` as an
*options-file* keyword (`LINK PTY3,SYS$INPUT/OPT` then a continuation line
`SYS$LIBRARY:PTD$SERVICES_SHR/SHARE`), not a DCL command-line qualifier - `LINK
foo,bar.exe/SHARE` on one line either falls back to the default `.OBJ` type (`%LINK-F-
OPENIN`) or reads the `.EXE` as if it were a plain object module (`%LINK-W-RECTYP`
"illegal record type"). Getting the continuation line to `LINK`'s `SYS$INPUT` through
`vaxctl run` needed care: `vaxctl run`'s `cmd` string is sent as one write terminated by a
single trailing `\r` (`vaxctl/vaxctl:485`), so a plain `\n` between "lines" in the Python
argument is sent as a literal LF byte with no intervening carriage return - DCL never sees
it as a new input line, and the whole thing gets parsed as one garbled command. Using `\r`
instead of `\n` between the two lines (`$'LINK ...\rSYS$LIBRARY:...\r'` in bash) fixed
that. `LINK`'s `SYS$INPUT/OPT` read then still blocks waiting for more options lines (no
`run` timeout fires - it's genuinely waiting on terminal input), so it needs an explicit
end-of-file: `vaxctl send --ctrl Z` (Ctrl-Z) closes the options input and lets `LINK`
proceed to completion. Worth remembering for any future on-VAX `LINK` against a shareable
image via `vaxctl`.

### What's still open (updated from section 15)

- **Window size** (`IO$_SETMODE` with terminal dimensions) - not yet looked at.
- ~~Integrating this into Dropbear's actual session code~~ - **done at the source level,
  see section 17.**
- Only tested with a single pending read in flight at a time; `PTD$CANCEL` for in-flight
  I/O on teardown is still unexercised.

## 17. Phase 3: PTY mechanism wired into Dropbear's real session code (2026-12-03)

**Status: source-complete, regression-checked on Linux, not yet built/linked on the VAX**
(see the last bullet below - that's a separate, larger undertaking of its own). This
replaces svr-chansession.c's Unix fork()+`pty_allocate()`+`exec()` model with sections
13-16's proven mechanism for a real interactive SSH session, not just a standalone probe.

**New file: `vms/vms_pty.c`/`vms_pty.h`.** Generalizes `probes_pty/pty_probe3.c`'s
single-shot script into a reusable `VmsPty` handle (`vms_pty_create()` →
`vms_pty_start()` → `vms_pty_read()`/`vms_pty_write()` → `vms_pty_close()`), multi-instance
(heap-allocated, not the probes' static globals - more than one pty channel per process is
possible in principle even without `fork()`, e.g. two session channels on one connection).
Two things needed for real traffic that the probes didn't need for a fixed test script:

- **A ring buffer** decouples "an AST delivered a chunk" from "the event loop got around to
  reading it". The next `PTD$READ` is only re-queued once the ring has room for another
  full chunk - real backpressure, not silent data loss, with a logged (not silent) overflow
  as a last-resort safety net sized generously relative to one chunk.
- **A single in-flight `PTD$WRITE`, tracked with its own completion AST** (the probes used
  `astadr=0`, fire-and-forget, fine for one scripted write). `vms_pty_write()` called while
  a write is still in flight returns `0` (nothing accepted, not an error) - the caller's
  data stays queued in Dropbear's own circular buffer and `writechannel()` retries it next
  event-loop pass. **Known inefficiency, not yet fixed:** the self-pipe fd used for the
  channel's `writefd` is always select()-writable (it's a loopback socket, not the real
  constraint), so a busy in-flight write causes a tight retry loop until the completion AST
  clears it, rather than the fd simply not being offered to `select()` as writable. Fine
  for correctness, wasteful of CPU on a single already-slow VAX if write latency is high;
  worth revisiting once there's a real server running to measure it on.

**`svr-chansession.c` changes, all `#ifdef __VMS`:**

- `sessionpty()`: `vms_pty_create()` (PTD$CREATE + GETDVIW) in place of `pty_allocate()`.
  `chansess->master` keeps its existing role as a Unix-code "do we have a pty yet" sentinel
  (any value `!= -1`) even though it's not a real fd on VMS - everywhere else that reads it
  (`sessionwinchange()`'s early-return, `ptycommand()`'s pty-allocated check) is left alone.
  No `pty_setowner()` equivalent: LOGINOUT establishes the real identity itself once the
  remote user's own VMS username/password are validated on the pty (section 13) - there's
  no separate "chown the tty" step the way a forked Unix shell needs.
- `sessionwinchange()`/`get_termmodes()`: still consume their payload bytes (packet framing
  has to stay in sync either way) but don't act on them yet - termios and `IO$_SETMODE`
  aren't wired up (previous bullet, section 16's open-items list).
- `ptycommand()`: **no `fork()`/`vfork()` at all.** `vms_pty_start()` (SYS$CREPRC against
  the pty `sessionpty()` already created) spawns LOGINOUT as a genuinely separate detached
  VMS process - simpler than the Unix path here, which has to fork dropbear itself just to
  get a process to `exec()` over. The returned self-pipe fd becomes both `channel->readfd`
  and `channel->writefd` (`bidir_fd = 1`, matching the existing meaning of that flag: one
  fd standing in for a bidirectional connection). `chansess->pid` is set to SYS$CREPRC's own
  VMS pid - not a Unix `pid_t` anything calls `waitpid()` on, just a meaningful nonzero
  value for the sentinel role described next.
- `sesscheckclose()`: the existing Unix logic waits for `chansess->exit.exitpid != -1`,
  normally set by `svr_chansess_checksignal()`'s `waitpid()`/`SIGCHLD` handling - none of
  which exists on VMS. Added a VMS branch: once `vms_pty_is_eof()` (set by the read AST
  the moment a `PTD$READ` comes back with an I/O error - LOGINOUT/the pty is gone) is true,
  synthesize `chansess->exit = {exitpid: chansess->pid, exitsignal: -1, exitstatus: 0}`.
  **Known simplification:** this is always a nominal "exited with status 0" - LOGINOUT's
  *real* exit code isn't propagated (would need something like polling `SYS$GETJPIW` on
  `JPI$_FINALEXC` before the process fully vanishes, or an exit-notification AST via
  `SYS$CREPRC`'s own completion mechanism - neither built yet). Good enough for the SSH
  client to see the session end cleanly; not good enough to report real command failure.
- `noptycommand()` (exec/subsystem requests without a pty - e.g. plain `exec`, SFTP): left
  **unimplemented** for VMS, returns `DROPBEAR_FAILURE` with a log message. This port's
  target is interactive shell access; non-pty command execution needs its own VMS
  mechanism (no fork to redirect fds onto, no pty to reuse) not even probed yet.
- `execchild()` (the Unix fork-child body: `clearenv()`, `execvp()`, etc.) is now `#ifndef
  __VMS` - it's unused on VMS and several of its calls aren't RTL functions this port has
  confirmed exist, so there's no reason to make the VMS compiler digest it.

**`common-channel.c` changes, both `#ifdef __VMS`, both deliberately small:** a VMS pty
channel's `readfd`/`writefd` are the self-pipe, not a real data-carrying fd - `select()`/
`FD_SET`/`FD_ISSET` in `setchannelfds()`/`channelio()` work on it completely unmodified
(it's a real loopback socket), so **no changes were needed there at all**. Only the two
places that call `read()`/`write()` directly on the fd needed a branch:

- `send_msg_channel_data()`: `vms_pty_read(channel->vms_pty, ...)` in place of `read(fd,
  ...)`, mimicking its return-value contract exactly (`>0` bytes, `0` = EOF, `-1`/`EAGAIN`
  = nothing ready) so none of the surrounding EOF/close-handling logic needed to change.
- `writechannel_fallback()` (this build has no `HAVE_WRITEV`, confirmed absent from
  `vms/config.h`): `vms_pty_write(channel->vms_pty, circ_p1, circ_len1)` in place of
  `write(fd, circ_p1, circ_len1)`, same contract (bytes accepted, or `0`, or `-1`/`errno`).

A new `struct Channel` field, `void *vms_pty` (`#ifdef __VMS`, forward-declared as `struct
VmsPty *` so `channel.h` doesn't need to include `vms_pty.h`), is how `common-channel.c`
reaches the handle without needing to know anything about `ChanSess`. `m_malloc`'s
`calloc()` backing means every new channel already has it zeroed - no extra init needed.

**Verification done:** the Linux build (`build-linux`) was rebuilt clean after every one of
the above changes (`#ifdef __VMS` keeps that build's code path byte-for-byte what it was
before) - `make dropbear` succeeds with only pre-existing, unrelated warnings.

**Verification *not* done, and the honest scope of "wired in" here:** this is a *source*
integration, reviewed against the proven mechanism from sections 13-16, not yet compiled or
linked on the VAX as part of a real `dropbear` server binary. **No full Dropbear server has
been built on the VAX at all yet** - everything on-VAX so far is the crypto library
(`CRYPTO.OLB`, section 8) plus standalone test probes (`vms/test/*.c`, `probes_pty/*.c`).
Compiling the other ~50-odd source files that make up the actual server (`svr-main.c`,
`svr-session.c`, `netio.c`, the auth paths, etc.) with DEC C and linking them against
`CRYPTO.OLB` and this new `vms_pty.c` is its own substantial next phase - likely to surface
further RTL gaps the same way `probes/rtl/` did for sockets, and a reasonable next step
before claiming an actual VAX SSH login works end to end.
- Also still open, carried over from section 16, and from this section:
  - `PTD$CANCEL` for in-flight read/write cancellation on teardown.
  - The write-retry busy-loop inefficiency noted above.
  - Real (non-nominal) exit-status propagation from LOGINOUT.
  - Window size / `IO$_SETMODE`.
  - Non-pty command execution (`noptycommand`).
  - **The actual on-VAX build/link of the full server** - the big one.

## 18. Phase 3: the full server, built and linked on the real VAX (2026-12-03)

**The big one from section 17 is done.** `DUA1:[DB.OBJ]DROPBEAR.EXE` exists, built entirely
from DEC C compiles of the real source tree on the actual VAX (not cross-compiled, not
simulated) - 44 modules (the trimmed Dropbear core/server set below, plus `vms_pty.c`,
`vms_random.c`, `vms_snprintf.c`), linked against `CRYPTO.OLB`'s object set (section 8) and
`SYS$LIBRARY:PTD$SERVICES_SHR`. It **runs**: `DROPBEAR` (no args) correctly refuses with
"Compiled without normal mode, can't run without -i" (confirms `NON_INETD_MODE 0`/
`INETD_MODE 1` took); `DROPBEAR -i` parses the flag, tries to load its host key, and fails
cleanly with "Failed loading /etc/dropbear/dropbear_rsa_host_key" / "No hostkeys available"
- real application logic, reached and exercised, not a crash. No host key has been
generated yet and no TCP/IP auxiliary-server (inetd-equivalent) entry points a real SSH
connection at it - an actual client login is the next milestone, not yet attempted.

**Build infrastructure, mirroring Phase 2's pattern exactly:**

- `vms/lists/dropbear_server.txt`: the trimmed file list (below), one path per line,
  `src/NAME.c` or `vms/NAME.c`.
- `vms/stage_server.sh`: run after `stage.sh`, adds every `src/*.h` header (flat, same
  `/INCLUDE` reasoning as Phase 2) and the server `.c` files to the existing stage tree.
- `vms/build_server.com`: `@BUILD_SERVER` compiles the whole list with DEC C; `@BUILD_SERVER
  ONE file.C` compiles one module (used throughout, to get fast single-file feedback loops
  instead of waiting through the whole list each time); `@BUILD_SERVER LINK` links
  `DROPBEAR.EXE`. All DEC C (unlike Phase 2, nothing here needs GCC's 64-bit arithmetic).

**The trimmed file list - what a Unix build's `Makefile` would call `COMMONOBJS +
CLISVROBJS + SVROBJS`, cut down by what `vms/localoptions.h` already disables (DSS, ECDSA/
Ed25519/SK keys, curve25519, ChaCha20-Poly1305/GCM, sntrup761/ML-KEM, PAM, all forwarding,
SFTP) and two more findings from this pass:**
- `sshpty.c` - entirely unused on VMS. Every one of its functions (`pty_allocate`,
  `pty_release`, `pty_setowner`, `pty_make_controlling_tty`, `pty_change_window_size`) only
  has call sites inside code already `#ifndef __VMS`'d out in section 17 (the Unix
  `ptycommand()`/`execchild()`) or `#ifdef __VMS`'d around (`sessionwinchange()`). Compiling
  it anyway hit real gaps (`grp.h`'s `gr_gid`, `TIOCSWINSZ`, termios flag constants) for code
  that would never run - excluding the file outright was simpler and more honest than faking
  values nothing reads.
- `connect_streamlocal()` (`netio.c`) - `#ifndef __VMS`'d out in place (file stays, this one
  function doesn't): its only caller is `svr-streamfwd.c` (not built - stream forwarding
  disabled), and it needs `struct sockaddr_un`/`AF_UNIX`, confirmed absent on this VAX's
  TCP/IP stack back in section 16.

```
src/dbutil.c        src/buffer.c         src/dbhelpers.c      src/bignum.c
src/signkey.c       src/rsa.c            src/dbrandom.c       src/queue.c
src/atomicio.c      src/compat.c         src/fake-rfc2553.c   src/ltc_prng.c
src/crypto_desc.c   src/dbmalloc.c       src/dbctype.c        src/gensignkey.c
src/genrsa.c        src/common-session.c src/packet.c         src/common-algo.c
src/common-kex.c    src/common-channel.c src/common-chansession.c src/termcodes.c
src/loginrec.c      src/listener.c       src/process-packet.c src/dh_groups.c
src/common-runopts.c src/circbuffer.c    src/list.c           src/netio.c
src/kex-dh.c        src/svr-kex.c        src/svr-auth.c        src/svr-authpubkey.c
src/svr-session.c   src/svr-service.c    src/svr-chansession.c src/svr-runopts.c
src/svr-main.c      vms/vms_pty.c        vms/vms_random.c      vms/vms_snprintf.c
```

**New: `NON_INETD_MODE 0` / `INETD_MODE 1` (`vms/localoptions.h`).** Matches the plan from
section 3 ("`fork daemon setsid`: Not used: inetd mode under the TCP/IP auxiliary server,
one process per connection") - this compiles every listening-socket/`fork()`-per-connection
code path out of `svr-main.c` entirely (`#if NON_INETD_MODE`, lines 86-411 in the upstream
source), which is also what made the undefined-`setsid`/`fork` link errors this pass hit
small and few: only `main_inetd()`'s own `setsid()` call (xinetd-compatibility best-effort,
return value already ignored) needed an `#ifndef __VMS`.

**New: `DROPBEAR_SVR_MULTIUSER 0` (`vms/localoptions.h`).** Default is 1; it drives a
temporary-`seteuid()`/`setegid()` dance in `svr-authpubkey.c`'s `checkpubkey()` (dropping to
the authenticating user's identity just to read their own `~/.ssh/authorized_keys` safely)
that has no VMS equivalent (`seteuid`/`setegid` confirmed missing, section 3) and no reason
to exist on VMS's model anyway - one SSH connection is one VMS identity for its whole
lifetime (section 17), established on the pty by LOGINOUT, not switched into mid-connection
by Dropbear itself. `common-session.c` has its own sanity check *against* `MULTIUSER 0`
(verifying the kernel really is non-multiuser, via `getgroups(0,NULL)` returning `ENOSYS`) -
skipped under `__VMS` too, since there's no `getgroups()` to ask and no Unix kernel privilege
question to sanity-check in the first place.

**`vms/vms_compat.h`, extended this pass** (small C-level gaps DEC C's own headers leave,
pulled in once from `src/includes.h`): `struct timespec` (`tv_sec`/`tv_nsec` only - no
`clock_gettime()` either, `gettime_wrapper()` already falls back to `gettimeofday()`),
`suseconds_t`, `socklen_t` (`typedef int` - this old TCP/IP stack predates the POSIX type),
`O_NOFOLLOW` (`0` - no symlinks on ODS-2 to protect against anyway), `TCP_NODELAY` (`1` -
**unverified against this VAX's own headers**, just the value every other sockets stack
this port has checked uses; `netio.c`'s `set_sock_nodelay()` already ignores `setsockopt()`'s
return value, so a wrong guess here degrades silently rather than failing loudly - worth
confirming for real once there's a session to measure, not a correctness/security risk
either way), `snprintf`/`vsnprintf` prototypes (**bug fixed this pass**: originally declared
as `vms_snprintf`/`vms_vsnprintf` with `#define snprintf vms_snprintf` macros, but
`vms/vms_snprintf.c` actually names its functions plainly `snprintf`/`vsnprintf` - the
mismatch compiled fine everywhere (just suppressed an "implicit declaration" warning) and
only broke at the very last step, `LINK` reporting `VMS_SNPRINTF`/`VMS_VSNPRINTF` undefined
in every module that had called the "renamed" version). Also added and then *removed* a
`LOG_PID`/`LOG_AUTHPRIV` pair (DEC C's own headers already define one of them differently -
`MACROREDEF` - and both were dead anyway once `DISABLE_SYSLOG` compiled out their one call
site, `dbutil.c`'s `startsyslog()`).

**Scalar fixes, one real bug class each, all `#ifdef __VMS` in shared files:**
- `rsa.c`'s exponent-blinding countermeasure needs `UINT64_MAX` as a real value to seed a
  64-bit random blind. DEC C's `uint64_t` (section 4's two-longword struct, real field names
  `__p1`/`__p2` from `DECC$RTLDEF.TLB`, confirmed in section 8's snprintf work) has no way to
  write that as a literal the way the GCC branch's `#define` does - a `static const uint64_t`
  with both words `-1` (all bits set) stands in for the macro instead (`vms_compat.h`).
- `common-algo.c`'s `crypto_int16/32/64_optblocker` (sntrup761-only, disabled) scalar-
  initializes the `int64_t` one with `= 0` - same two-longword-struct problem, one line,
  `#if DROPBEAR_SNTRUP761` around all three (unused either way once guarded).
- `session.h`'s `struct clientsession.saved_tio` (`struct termios`, client-only,
  `cli-chansession.c` - no client build on VMS at all) and `termcodes.c`'s `termcodes[]` table
  (every entry a termios flag/control-char constant - `VINTR`, `CS7`, `ICANON`, ... all
  undeclared without `<termios.h>`) both only matter to code this port already skips under
  `__VMS` (section 17's `get_termmodes()` switch, and the client). `termcodes[]` still has to
  exist and be indexable either way (the lookup itself isn't skipped, just unused once
  found) - replaced with one `{0, 0}` entry under `__VMS` rather than threading `#ifdef`
  around 90-odd individual table rows.
- `dbutil.c`'s `disallow_core()` (`setrlimit(RLIMIT_CORE, ...)` - no `getrlimit`/`setrlimit`
  on VMS, section 3) and `svr-auth.c`'s `svr_switch_user()` (`setgid`/`initgroups`/`setuid` -
  dead code on VMS even before this pass, see `DROPBEAR_SVR_MULTIUSER` above: both of its
  call sites were already compiled out, it just hadn't been given its own `#ifndef __VMS`
  yet) both become VMS no-ops/excluded entirely - known limitations, not correctness bugs
  (VMS has no process-dump-on-crash setting to disable in the first place; no privilege to
  switch either, LOGINOUT already did that on the pty).
- `svr-auth.c`'s auth-failure delay (timing-attack/user-enumeration mitigation) used
  `nanosleep()` (missing, section 3) - replaced under `__VMS` with a loop of confirmed-present
  `usleep()` calls (whole seconds first, since `usleep()`'s own guaranteed range is under one
  second, then the sub-second remainder) - same delay, different primitive, no weakening of
  the countermeasure itself.
- `svr-session.c`'s message-dispatch table unconditionally references
  `svr_recv_msg_global_request` (real implementation in `svr-forward.c`, not built - all
  forwarding disabled). Added a VMS-only stub right in `svr-session.c`: consumes the request
  name/want-reply payload (packet framing) and replies `SSH_MSG_REQUEST_FAILURE` if a reply
  was wanted, same as what `svr-forward.c`'s own disabled-feature branches already do for
  every individual forwarding type.

**Two real VMS/DCL mechanics, not C-level at all:**
- **Quoted relative `#include`s don't resolve on VMS.** `src/includes.h`'s
  `#include "../libtomcrypt/src/headers/tomcrypt.h"` (under `BUNDLED_LIBTOM`, always set) and
  `svr-chansession.c`/`common-channel.c`'s `#include "../vms/vms_pty.h"` (section 17) both hit
  `%CC-F-NOINCLFILEF` with the literal relative-path string as the "file not found" name -
  DEC C's quoted-include search doesn't retry a failed relative path by basename against
  `/INCLUDE`. Fixed in `includes.h` by using plain `<tomcrypt.h>`/`<tommath.h>` under
  `__VMS` (both already flattened into `DUA1:[DB.INC]` by `stage.sh` for Phase 2) and in the
  two `vms_pty.h` includes by just dropping the `../vms/` prefix (`"vms_pty.h"`, same
  flattening) - neither line is ever reached on Linux (`#ifdef __VMS`/already-VMS-only files),
  so nothing to keep in sync there.
- **A wildcard or a named options file can't go inside a `SYS$INPUT/OPT` options stream.**
  Tried `LINK/EXE=... SYS$INPUT/OPT` with `*.OBJ` as the first data line (`LINK-F-OPTSYNERR`,
  "no wildcard permitted" from the underlying `LIB$` call) and then, after switching the
  primary objects to a real command-line argument, tried referencing `CRYPTO.OPT` *from
  inside* that same `SYS$INPUT` stream as a `filename/OPT` data line (`OPTSYNERR` again, on
  exactly that line, regardless of `/OPT` vs `/OPTIONS` spelling). Final working shape, closer
  to `build_crypto.com`'s own already-proven pattern: every file-based option
  (`SERVER.OPT`, `CRYPTO.OPT`) goes directly on the `LINK` command line; `SYS$INPUT/OPT`
  carries only the plain shareable-image/library lines (`PTD$SERVICES_SHR/SHARE`,
  `GCCLIB.OLB/LIBRARY`) it already worked for. `SERVER.OPT` itself is generated at `LINK`
  time from `vms/lists/dropbear_server.txt`'s basenames (DCL `OPEN/READ` + `F$LOCATE`/
  `F$EXTRACT`) rather than a bare `*.OBJ` wildcard, because `DUA1:[DB.OBJ]` is one flat
  directory shared with every Phase 2 crypto object - a wildcard there would double up with
  `CRYPTO.OPT`'s own explicit list and `LINK` would reject the duplicate symbols.

**`/EXTERN=COMMON` added to `BUILD_SERVER`'s `CC` invocation** (matching `build_crypto.com`'s
DEC C modules, section 4's "DEC C must use the same model or it can't see GCC's data"):
without it, `CRYPTO_DESC.OBJ`/`RSA.OBJ`/etc (which reference `aes_desc`/`sha256_desc`'s
*data*, compiled under the default extern model) disagreed with `SHA256.OBJ`/`AES.OBJ`
(GCC, `/EXTERN_MODEL=COMMON_BLOCK`) on those same globals' psect attributes - `LINK-W-
NUDFSYMS` (undefined `AES_DESC`/`SHA256_DESC`) the first time, `LINK-W-MULPSC` ("conflicting
attributes", now just a merged-psect warning, not a failure) once the model matched.

**Severity bug in `BUILD_SERVER`'s own pass/fail bookkeeping, fixed mid-pass:** DCL's plain
`IF $STATUS` only passes severities Success(1)/Information(3) - a compiler **Warning**(0) on
an otherwise-clean compile (a macro redefinition, a signed/unsigned pointer mismatch) or a
clean `LINK` with only `MULPSC`/`WRNERS` warnings both read as "unsuccessful" to that test,
even though a real `.OBJ`/`.EXE` was produced. Every pass/fail check in `BUILD_SERVER.COM`
(`compile_one` and the `LINK` step) now masks `$STATUS` to its 3-bit severity field and only
counts Error(2)/Severe(4) as failures - confirmed against `DROPBEAR.EXE` actually existing
(`DIRECTORY`) the first time `LINK` itself hit this.

**Two DCL loop bugs in `BUILD_SERVER.COM` itself, caught by comparing "files compiled" to
the file list's own length, not by any error message** (both loops *appeared* to finish
successfully - zero failures reported - while silently skipping files):
- `do_vms`'s `f$search("DUA1:[DB.VMS]VMS_PTY.C,DUA1:[DB.VMS]VMS_SNPRINTF.C", 2)` never
  actually matched either file - `f$search`'s iterative/context-based repeated-call behaviour
  is for walking a *wildcard* spec, not a literal comma-separated list of exact filenames.
  The loop's `f .eqs. ""` check hit true on the very first call and fell straight through to
  the summary, so neither file was ever compiled - invisible until `LINK` reported
  `VMS_PTY`/`VMS_SNPRINTF`-prefixed symbols as undefined ("file not found" opening
  `VMS_PTY.OBJ`, since the `.OBJ` had simply never been produced). Fixed by calling
  `compile_one` on each exact filename directly, no search loop needed for just two files.
- A stale `SSHPTY.C`/`.OBJ` from before this pass's own file-list edit (`sshpty.c` excluded,
  above) was still sitting in `DUA1:[DB.SRC]` from an earlier upload - `do_src`'s
  `f$search("DUA1:[DB.SRC]*.C", 1)` wildcard (correctly) picked it up anyway and recompiled
  it, failing on the same `gr_gid`/`TIOCSWINSZ` gaps the file was excluded *for*. `upload.sh`
  only ever adds files, never removes ones no longer in the local stage - a reminder that
  removing a file from `vms/lists/*.txt` needs an explicit `DELETE` on the VAX side too, not
  just a re-stage/re-upload.

**Verification done:** `build-linux` rebuilt clean after every edit in this pass (all
`#ifdef __VMS`/VMS-only new files, so the non-VMS build's object code is unaffected) -
`make dropbear` succeeds with only the same pre-existing unrelated warnings as every earlier
phase. On the real VAX: all 44 files compile with zero errors (`BUILD_SERVER`), `LINK`
produces `DROPBEAR.EXE` (confirmed to exist via `DIRECTORY`, since `LINK`'s own warning-level
exit status needed the severity fix above to read as success), and the binary **runs** -
both the no-args refusal and the `-i`-with-no-hostkey failure are exactly the messages the
real Dropbear source produces for those conditions, reached by walking through
`main()`/argument parsing/host-key loading on real VAX hardware for the first time.

**Verification *not* done, and the honest scope of this pass:** no SSH client has connected
to this binary, because nothing points real inbound traffic at it yet - no host key exists
(`dropbearkey`/`dropbear -R` not yet run) and no TCP/IP Services auxiliary-server entry
(the VMS inetd equivalent the `INETD_MODE` design in section 3 assumes) has been configured
to spawn `DROPBEAR -i` with a connection's socket on `SYS$INPUT`/`SYS$OUTPUT`. That - host
key generation, the auxiliary-server entry, and a real `ssh`/`dropbear` client login - is the
next milestone, and is where the open items below (window size, real exit status, non-pty
exec, the write-retry busy loop) would first become visible/testable rather than just
theoretical.

**Also still open, carried over or newly found this pass:**
- `PTD$CANCEL` for in-flight read/write cancellation on teardown (section 16/17).
- The write-retry busy-loop inefficiency (section 17).
- Real (non-nominal) exit-status propagation from LOGINOUT (section 17).
- Window size / `IO$_SETMODE` (section 17; `termcodes[]`'s payload bytes are still consumed
  for framing but never applied, same as before - just now via an all-zero table).
- Non-pty command execution (`noptycommand`, section 17) - still unimplemented.
- `TCP_NODELAY`'s value (`1`) is an unverified guess, not confirmed against this VAX's own
  TCP/IP Services headers - low-risk (silent perf-only fallback, not correctness/security)
  but worth checking for real once there's a session to measure it on.
- **Generating a real host key, wiring up the TCP/IP auxiliary-server entry, and an actual
  end-to-end SSH client login** - the next milestone, not yet attempted (immediately above).

## 19. Phase 3: the SSH login attempt - UCX's inherited socket, and the real blocker found (2026-12-03)

**Status: infrastructure built and working end to end up to the point of a real architectural
mismatch, found by direct measurement on the VAX, not guessed.** This section covers wiring
a real inbound TCP connection to `DROPBEAR.EXE` for the first time - host key generation,
the TCP/IP Services (UCX) auxiliary-server entry, and what a real connection attempt
actually does - ending in a precise, confirmed blocker: **UCX's `select()` doesn't work on
the socket this auxiliary-server-spawned process inherits**, which the whole Dropbear event
loop depends on for its one server connection. Fixing that is its own phase (sketched at the
end), not attempted here.

### Host key: generated via `-R`, lazily, on first real use

`vms/localoptions.h` overrides `RSA_PRIV_FILENAME` (`default_options.h`'s own value is the
Unix path `/etc/dropbear/dropbear_rsa_host_key`, which doesn't land anywhere real through
DEC C's path translation) to a native VMS spec, `DUA1:[DB.ETC]DROPBEAR_RSA_HOST_KEY.DAT`
(`DUA1:[DB.ETC]` created once by hand, same convention as every other `DUA1:[DB...]`
directory in this port). `-R` (`svr_opts.delay_hostkey`) defers key loading until the first
real KEX (`svr-kex.c`'s `signkey_generate()` path already in the server build, section 18) -
exactly matched to `INETD_MODE`, where there's no long-lived daemon process to generate the
key at startup the way a normal `dropbear -R`-less listener would.

### Entropy seed file: the install step from section 12's design, done for real

Section 12 designed this but explicitly left it undone ("a TODO for the harness once this
lands"). Done now: 32 bytes of real entropy from this PC's own `/dev/urandom`, uploaded as
`DUA1:[DB.ETC]DROPBEAR_SEED.DAT` via `vaxctl put --binary` (ASCII transfer would corrupt
arbitrary bytes), the local copy securely deleted immediately after, file protection set to
`(SYSTEM:RW, OWNER:RW, GROUP:, WORLD:)` - as sensitive as a host key, per the design. A
logical name `DBRANDOM_SEED` (`DEFINE/SYSTEM/EXEC DBRANDOM_SEED DUA1:[DB.ETC]`) points
`vms_random.c`'s hardcoded `DBRANDOM_SEED:DROPBEAR_SEED.DAT` at it. **Not yet done:** this
logical only exists for the current boot (defined interactively, not from `SYSTARTUP_VMS.COM`)
- a real deployment needs it made permanent there.

### `DROPBEAR_RUN.COM` / the UCX service entry

```
$ DROPBEAR :== $DUA1:[DB.OBJ]DROPBEAR.EXE
$ DROPBEAR "-i" "-R"
$ EXIT
```
registered with
```
UCX SET SERVICE DROPBEAR_SSH /PORT=22 /PROTOCOL=TCP /PROCESS_NAME=DBSSH /USER_NAME=SYSTEM
    /FILE=DUA1:[DB.ETC]DROPBEAR_RUN.COM /LIMIT=5 /FLAGS=LISTEN
UCX ENABLE SERVICE DROPBEAR_SSH
```
- UCX is this VAX's TCP/IP product (DEC TCP/IP Services, formerly "UCX"), and
`TCPIP$INETACP` is its inetd-equivalent auxiliary server, already running. The host's SIMH
config (`mv3900/mv3900.ini`, predating this session) already NATs host port 2222 to the
VAX's 10.0.2.15:22 - this was anticipated, not newly wired up.

**Two real DCL/UCX mechanics worth recording:**
- **Quoted-argument case preservation.** A `RUN foo.exe` doesn't pass arguments the way a
  foreign command does; `DROPBEAR :== $image` then `DROPBEAR -i -R` *looked* right but
  failed ("Missing argument") - DCL **downcases unquoted foreign-command arguments**.
  `-R` became `-r` (a real flag, expecting a keyfile argument next - hence the misleading
  "Missing argument" rather than an obviously-wrong-flag error) and `-F` became `-f`
  (genuinely invalid, confirmed by the resulting "Invalid option -f"). Fixed by quoting
  each flag: `DROPBEAR "-i" "-R"` (used in both the interactive tests and `DROPBEAR_RUN.COM`).
- **`UCX SET SERVICE` with only some qualifiers can silently corrupt the service record**
  rather than merge cleanly with the existing one - seen as `User_name: not defined` (even
  right after explicitly setting it), a `SET SERVICE` with only `/FILE=` not taking effect
  at all (`UCX SHOW SERVICE/FULL` kept showing the old file), and eventually an outright
  `%TCPIP-E-STARTERROR ... Service User_name is incorrect -RMS-E-RNF` on `ENABLE`. The
  reliable pattern that was eventually settled on: always re-issue the *entire* `SET
  SERVICE` line with every qualifier (`/PORT /PROTOCOL /PROCESS_NAME /USER_NAME /FILE
  /LIMIT /FLAGS=LISTEN`) together in one command, never incrementally; `DISABLE SERVICE`
  then `ENABLE SERVICE` to reset a stuck `Active:` connection counter (seen stuck above 0
  after several failed/aborted connection attempts, persisting across later attempts in a
  way that looked like - but wasn't - the real symptom).

### The actual connection attempts: what each successive fix uncovered

Each of these was hit for real on an actual inbound TCP connection through the NAT
(`ssh -p 2222 ... 127.0.0.1`), not reasoned about in the abstract - and each one's fix came
from the *previous* section's own established pattern (an `#ifdef __VMS` branch skipping or
substituting the one Unix-specific thing), applied to a newly-discovered call site each
time:

1. **`get_socket_address(0, ...)` → `getsockname()` fails, "invalid i/o channel".**
   `main_inetd()`'s one call (just for a "Child connection from x:y" log line) skipped
   outright under `__VMS`. Then the *same* failure resurfaced from two more call sites this
   pass hadn't touched yet - `svr_session()`'s `svr_ses.addrstring` (connection-info
   logging) and `svr_ses.remotehost` (utmp/PAM accounting, neither active on VMS) - both
   given fixed placeholder strings under `__VMS` instead. (`svr-chansession.c`'s fourth call
   site, `make_connection_string()`, turned out to already be excluded: it's
   `#if !DROPBEAR_VFORK`, and `DROPBEAR_VFORK` defaults to 1 whenever `HAVE_FORK` isn't
   defined - true here, section 3 - with no edit needed.)
2. **`setnonblocking(0)` → `fcntl(F_GETFL)` fails, `EINVAL`.** Confirmed (next point) that
   the *older* BSD mechanism, `ioctl(fd, FIONBIO, ...)`, fails too (`EBADF`) - so there's no
   POSIX-level way to make this descriptor non-blocking at all. Made a no-op under `__VMS`
   (stays blocking; low risk here since the only other caller, `ptycommand()`'s self-pipe,
   never actually depends on its own blocking mode either - it's only ever read right after
   `select()` already said it's readable).
3. **`select()` on fd 0 itself → fails, `ENOTSOCK` ("socket operation on non-socket").**
   **This is the real blocker**, found via a small standalone diagnostic
   (`probes_pty/probe_inetd.c`, swapped in for `DROPBEAR.EXE` in the UCX service's run file
   temporarily, then restored) built specifically to pin down exactly this question after
   steps 1-2 kept surfacing one call at a time in the full, slow rebuild/recompile/relink
   loop - the same "isolate it in a minimal test first" discipline this port has used
   throughout (sections 13-16's PTY probes, the snprintf work). Measured directly on fd 0
   of a real inbound connection:
   | Call | Result |
   | --- | --- |
   | `getsockname(0, ...)` | fails, `EBADF`-family "invalid i/o channel" |
   | `fcntl(0, F_GETFL)` | fails, `EINVAL` |
   | `ioctl(0, FIONBIO, &one)` | fails, `EBADF` |
   | `write(1, "probe-hello", 13)` | **succeeds**, all 13 bytes |
   | `select(1, {0}, NULL, NULL, 3s)` | **fails, `ENOTSOCK`** |
   | `read(0, buf, 16)` | returns 0 (EOF - the test client had already disconnected) |

   **The pattern this reveals:** UCX's auxiliary server hands this process its connection as
   plain `SYS$INPUT`/`SYS$OUTPUT` (fd 0/1) - genuinely usable for direct `read()`/`write()`,
   which is why the SSH protocol bytes themselves would transfer fine - but it is **not**
   registered in UCX's own internal socket table the way a descriptor from `socket()`/
   `accept()` would be, so every BSD-socket-introspection or -control call that goes through
   that table (`getsockname`, `fcntl`, the older `ioctl(FIONBIO)`, and critically `select()`)
   rejects it as not a socket at all. Dropbear's whole event loop (`common-session.c`'s main
   loop, `setchannelfds()`/`channelio()` in `common-channel.c`) is built around multiplexing
   every active fd - the connection, every open channel, the pty self-pipe, the signal pipe -
   through one `select()` call each pass. **A descriptor `select()` itself refuses to touch
   can't be multiplexed with anything else in that loop at all**, which is a different and
   harder problem than the read()/write()-redirection fix this port already built for the
   pty (section 16-17's self-pipe trick) - that trick works *because* the self-pipe side
   handed to `select()` is a real loopback socket; here, the thing that needs to go into
   `select()` is the one descriptor UCX itself won't let any BSD socket call touch.

**Confirmed working, this pass, in order:** host key generation on first connection, the
entropy seed file's read-mix-rewrite step (no complaint logged after it was seeded), the
UCX service accepting and spawning a real connection for a real inbound TCP SYN (`Active:`
count incrementing, a real VMS process existing briefly), and three successive rounds of
`get_socket_address`/`setnonblocking` call sites being found, fixed, and gotten past -
each confirmed by the *next* distinct failure message appearing in `DROPBEAR_RUN.LOG`
(`DEFINE/USER SYS$ERROR` to a log file, since `SYS$ERROR` can't be the connection socket
itself) rather than the same one repeating. The last one before this section's blocker:
`"Exit before auth from <unknown:0>: Error in select"` - confirming the real SSH session
setup (host key, entropy, the version banner, `common_session_init()`) had all already
completed by the time `select()` itself failed.

**Not yet attempted, and why it's a separate phase:** the real fix is almost certainly the
same shape as the pty's own self-pipe trick, applied to the *main connection* instead of a
channel - have a dedicated thread/AST-driven mechanism do the actual `$QIO`-level reads and
writes against whatever the real VMS I/O channel underneath fd 0/1 is (not through UCX's
BSD emulation layer, which is precisely what doesn't support this), signalling a loopback
socket that *is* select()-able for the rest of the event loop to multiplex normally. Finding
the right primitive for that (is there a way to get the raw $QIO channel number UCX's CRTL
hands out for an inherited socket fd? does `$QIO` work on it directly even though `select()`
doesn't?) is new research, not a small follow-on fix - this section stops at having pinned
down precisely what's broken and why, rather than guessing at a fix without being able to
verify it the way every other piece of this port has been verified.

**Housekeeping:** the UCX service and `DROPBEAR_RUN.COM` are left pointing at the real
`DROPBEAR.EXE` (not the diagnostic probe), `Active:`/connection-limit state reset, ready for
whoever picks up the `select()` problem next.

## 20. Phase 3: switching to a self-listening server, and the first successful SSH login (2026-12-03)

**Status: done. A real SSH client, over the network, through the NAT, completed a full
handshake against `DROPBEAR.EXE` running on the real VAX** - version exchange, KEXINIT
algorithm negotiation, Diffie-Hellman key exchange, RSA host-key verification (the client
wrote it to its own `known_hosts`), and authentication negotiation, ending in the correct,
expected `Permission denied (publickey)` for a user with no matching key. This is the
milestone section 19 was building toward - reached by abandoning `INETD_MODE` (sections
17-19's design) for `NON_INETD_MODE` instead, once section 19's `select()`-on-`ENOTSOCK`
finding turned out to be only the first of several UCX-specific gaps along a completely
different mechanism.

### Why `INETD_MODE` was abandoned, confirmed by direct measurement

Section 19 found that UCX's auxiliary-server connection handoff isn't a real BSD socket -
`select()` fails with `ENOTSOCK` on it. The natural question before redesigning anything:
is that specific to the handoff mechanism, or does UCX's `select()`/`accept()` just not work
properly in general? Answered directly with two small probes
(`probes_pty/probe_accept.c`, `probes_pty/probe_listen_select.c`), run against a socket
this process created and `accept()`ed **itself** (`socket()`/`bind()`/`listen()`/`accept()`,
no auxiliary server involved):

| Call (on a self-accepted socket) | Result |
| --- | --- |
| `getsockname()` | works |
| `select()` on the listening socket, no pending connection | correctly blocks/returns not-ready |
| `select()` on the accepted connection | works |
| `accept()` itself | works - **once the `*addrlen` bug below was found and fixed** |

Everything works on a self-accepted socket. The problem genuinely is the auxiliary-server
handoff specifically, not UCX's sockets in general - so the fix is to stop using that
handoff: Dropbear listens for its own connections (`NON_INETD_MODE`), the design sections
17-19 deliberately avoided because of no `fork()` (section 3). Avoided a different way
instead: `DEBUG_NOFORK` (upstream's own GDB-debugging flag, "run with no forking of child
processes... pass -F as well") takes the "child" branch of the accept loop unconditionally,
in the same process, handling exactly one connection and then exiting - no `fork()` needed.
Something external then restarts the listener for the next connection (a DCL loop around
`DROPBEAR "-F" "-R"`, not yet made a permanent startup job - see open items).

`vms/localoptions.h`: `NON_INETD_MODE 1` / `INETD_MODE 0` / `DEBUG_NOFORK 1`.

### Four more real bugs, each found by direct measurement, each a small `#ifdef __VMS` fix

1. **No `getaddrinfo()` at all** (`ENOSYS`, confirmed directly -
   `probes_pty/probe_getaddrinfo.c` - despite `freeaddrinfo()`/`getnameinfo()`/
   `gai_strerror()` being present, section 1's probe table). `netio.c`'s `dropbear_listen()`
   only ever needs one numeric-port, IPv4, loopback-or-every-interface address - built that
   one `addrinfo` node by hand under `__VMS` instead of calling `getaddrinfo()` at all.
2. **`daemon()` needed a real symbol for the first time.** `vms/config.h` had deliberately
   left `HAVE_DAEMON` defined to skip `compat.c`'s own `fork()`/`setsid()`-based fallback
   (section 18) - fine while `NON_INETD_MODE 0` meant nothing called it, but
   `main_noinetd()`'s startup path does call it (unless given `-F`) once `NON_INETD_MODE 1`.
   `compat.c` now has its own `#ifdef __VMS` no-op `daemon()` (nothing to background into
   in the first place) *ahead of* the `HAVE_DAEMON`-guarded fallback, and `HAVE_DAEMON` is
   no longer defined in `vms/config.h` (it would skip the new VMS version too).
3. **`accept()`/`getnameinfo()` reject an `*addrlen` input bigger than the real address
   family's struct size** - confirmed directly, `errno` decoding to `"invalid buffer
   length"` (`probes_pty/probe_accept.c`, passing `sizeof(struct sockaddr_storage)` - 128
   bytes, `fake-rfc2553.h`'s IPv6-sized placeholder - instead of the real `sockaddr_in`,
   16 bytes, this IPv4-only port actually uses). This was the one that looked most like a
   bug *in this port's own new code* rather than a UCX quirk, and took the longest to
   isolate: the symptom was a **tight busy-loop** (`select()` on the listening socket
   correctly reports a connection pending - there genuinely is one - but `accept()` fails
   to ever dequeue it, so `select()` keeps reporting it forever), easy to initially mistake
   for slow RSA/DH computation (which *also* produces a CPU-pegged, low-I/O process - the
   two needed watching the actual I/O-count trend, not just CPU time, to tell apart; see
   the timing section below). Fixed at the one call site that matters at runtime
   (`svr-main.c`'s `accept()`, hardcoded to `sizeof(struct sockaddr_in)` under `__VMS`) and
   properly for any future caller of `netio.c`'s `get_socket_address()`/`getaddrstring()`
   (defining `HAVE_STRUCT_SOCKADDR_STORAGE_SS_FAMILY`, an accommodation already built into
   `getaddrstring()` upstream for exactly this kind of platform, just never switched on).
4. **A real `pipe()` mixed into the same `select()` fd_set as a real socket fails the
   whole call with `ENOTSOCK`** - confirmed directly once a real connection's `childsock`
   joined `common-session.c`'s `ses.signal_pipe` (a genuine `pipe()`, used for internal
   wakeups) in the same `select()`. The exact same class of problem sections 16-17 already
   solved once for the pty's own self-pipe (a loopback TCP socket pair instead of a real
   Unix pipe, since VMS has neither `socketpair()` nor `AF_UNIX` either) - `vms_pty.c`'s
   `make_selfpipe()` is now exposed as `vms_make_selfpipe()` (`vms/vms_pty.h`) and reused
   directly for `ses.signal_pipe` under `__VMS`, rather than writing a second copy of the
   same mechanism.
5. **VMS file specs don't allow a second `.`, and VMS has no Unix `link()`.**
   `gensignkey.c`'s atomic host-key-write idiom (write to `name.tmpPID`, hard-link over the
   real name, unlink the temp) hit `"file specification syntax error"` on the temp name
   itself the first time a key actually had to be *regenerated* (not just loaded) during
   this phase's testing - a repeatedly-interrupted earlier generation (this session's own
   `STOP/ID` kills, mid-write) had left a corrupt key file, so `readhostkey()` failed and
   `signkey_generate()` ran for real for the first time. Skips straight to the same
   direct-write fallback upstream already has for systems without proper hard-link support
   (`EPERM`/`EACCES`/`ENOSYS`) - non-atomic, acceptable here (a single-user hobby VAX, no
   concurrent key generation to race).

### Real timing on this VAX, measured directly (and how to tell it apart from a hang)

With a full cold start (no host key yet, empty-ish entropy pool state) - host key
generation (RSA-2048) plus one full DH-group14-sha256 key exchange with RSA-sha256 signing
together take **roughly 8 minutes** on this emulated VAX; with an already-generated host
key, the DH exchange plus signing alone was measured at **about 3:48**. Both are far past
section 9's `"≈32s emulator"` estimate for the key-exchange math alone - that number
predates this testing and, on reflection, most likely didn't account for RSA's
exponent-blinding side-channel countermeasure (section 18's `UINT64_MAX` fix touched this
code without re-measuring it) stacked on top of DH's own modexp. **Not investigated
further this pass** - correctness mattered more than speed for reaching a first login, and
a slow-but-working login is a sound place to stop before any more speed work. Distinguishing
"still genuinely computing" from "stuck" by eye, with nothing but `SHOW SYSTEM`, needs
**both** figures, not just CPU time: a real `mp_exptmod()` run shows climbing CPU time with
an essentially **flat I/O count** (bignum math does no I/O); the `accept()` busy-loop bug
above showed climbing CPU time **and** a fast-climbing I/O count (each failed retry is a
real syscall) - the two look identical on CPU time alone, and only the I/O trend tells them
apart without adding logging.

### Housekeeping

The UCX `DROPBEAR_SSH` auxiliary-server service (sections 18-19) is disabled, not removed
(`UCX DISABLE SERVICE DROPBEAR_SSH`) - no longer used, but left in the service database in
case it's wanted again for comparison. `vms/probes_pty/probe_inetd.c`, `probe_netio.c`,
`probe_accept.c`, `probe_listen_select.c`, `probe_getaddrinfo.c`, `probe_gettimeofday.c` are
the standalone diagnostics behind every finding above and in section 19 - kept as a record
of what was actually measured, same as every earlier probe in this port.

### Still open

- **Make the listener restart permanent.** Right now, serving a second connection means
  manually re-running `DROPBEAR "-F" "-R"` (via `SPAWN` or interactively) after the first
  one ends - needs a real supervising loop (a DCL command procedure restarting it forever,
  run as a detached/batch job from `SYSTARTUP_VMS.COM` or similar), not yet built.
- **`DBRANDOM_SEED` logical name only defined for the current boot** (section 19) - still
  needs making permanent for a real deployment.
- Everything already open from sections 17-19 that this phase didn't touch: `PTD$CANCEL`,
  the pty write-retry busy-loop, real exit-status propagation, window size/`IO$_SETMODE`,
  non-pty command execution, the unverified `TCP_NODELAY` value.
- **A real authenticated login, exercising the pty mechanism (sections 13-17) end to end
  for the first time with a genuine connection** - this phase only exercised KEX/auth
  negotiation up to the point of key-based rejection; nothing has yet driven a session
  through to `ptycommand()`/`LOGINOUT` on a real connection. The natural next milestone.

## 21. Phase 3: a real authenticated login, end to end, through the pty (2026-12-03)

**Status: done.** A real `ssh` client, authenticating with a real RSA keypair against a real
VMS account (`CHARLES`, already present on this system - not created for this), completed
public-key authentication and reached a genuine `LOGINOUT` session on a real VMS pty -
the actual `Welcome to OpenVMS (TM) VAX Operating System, Version V7.3` banner and
`Username:` prompt, generated by VMS itself, arrived over the SSH channel:

```
 Welcome to OpenVMS (TM) VAX Operating System, Version V7.3

Username:
```

This is the pty mechanism (sections 13-17) exercised by a genuine SSH connection for the
first time - everything before this (sections 18-20) only ever reached KEX/auth
negotiation. Per the standing rule (never type/read/set VMS passwords), the client was
given no input and left to time out on its own (`Error reading command input` /
`Timeout period expired`, LOGINOUT's own messages once nothing arrived) - the same
stopping point this port's standalone probes used by design back in section 14.

### Getting there: three more real bugs, all specific to this being the *first* real
### pubkey-authenticated session (nothing before this exercised these code paths at all)

1. **`DROPBEAR_SVR_MULTIUSER 0` (section 20's own fix) had an unrelated side effect**:
   `checkusername()`'s `uid != ses.authstate.pw_uid` check (meant to stop a non-multiuser
   *Unix* build quietly letting anyone log in as whoever it happens to be running as)
   rejected every login that wasn't for the *server process's own* VMS account - which on
   this port is never the point. The real identity switch happens on the pty, via
   `LOGINOUT`, regardless of which account the long-running listener itself happens to run
   under (sections 13-17's whole design) - `#ifndef __VMS` around the check.
2. **The `/etc/shells` validation (`getusershell()`) is a pure Unix convention** with
   nothing to validate against on VMS - no login shell concept at all, `LOGINOUT` handles
   the entire session. `#ifndef __VMS` around the whole block.
3. **`ses.authstate.pw_dir` comes back from VMS's own `getpwnam()` as a native VMS
   directory spec** (`"DUA1:[CHARLES]"`), confirmed directly by logging it - not a Unix
   path. `authorized_keys_filepath()`'s generic `"%s/.ssh/authorized_keys"`-style
   concatenation (Unix-style, assuming `pw_dir` is a Unix path a tilde-expansion can extend
   with a plain `/`) produces an unparseable hybrid string
   (`"DUA1:[CHARLES]/.ssh/authorized_keys"`) that `checkpubkeyperms()`'s `open()` then
   fails on silently (TRACE-only, no `dropbear_log` - this took several added debug
   `dropbear_log()`s to actually see, since nothing in the normal log output distinguished
   it from the key simply not matching). Fixed with a VMS-specific path builder (replace
   `pw_dir`'s trailing `"]"` with `".SSH]AUTHORIZED_KEYS."`, matching this port's own
   single-flat-subdirectory installation convention - `~/.ssh`'s generic meaning isn't
   reinterpreted, VMS has no real per-user flexibility to offer over this one fixed shape
   anyway) and a VMS-specific `checkpubkeyperms()` (no `/` to walk up by splitting on, so
   just `checkfileperm()` the file and its one containing directory directly, derived by
   finding the matching `]` instead).

**One more real bug, found and fixed mid-debugging, worth its own line**: the first VMS
path-builder fix used `snprintf(..., "%.*s%s", (int)homelen, home, suffix)` - a dynamic
(`*`) precision specifier - and **crashed the server outright** the moment it ran. This
port's own `vms_snprintf.c` (section 8) explicitly documents that it does **not** support
`*` width/precision (scoped to exactly what Dropbear's own C sources pass it, and nothing
in them ever uses `*`) - this was the first call site in the *port's own new code*, not
Dropbear's, to violate that documented scope. Fixed both new call sites (the path builder,
and the matching one in `checkpubkeyperms()`) with plain `memcpy()`/fixed-length
`snprintf()` instead of a dynamic precision. Worth remembering for any future `#ifdef
__VMS` code in this port: `%.*s`/`%*d`-style dynamic width or precision is not available,
full stop, not just unverified.

### Test fixture, for the record

A throwaway RSA keypair (`ssh-keygen`, generated on the PC, private half never leaves it)
was installed as `DUA1:[CHARLES.SSH]AUTHORIZED_KEYS.` for this test, against the
already-existing `CHARLES` account (not created for this port - confirmed via `AUTHORIZE
LIST`, never touching any password). `DUA1:[CHARLES]`'s own protection also needed
tightening (`SET PROTECTION=(SYSTEM:RWED,OWNER:RWED,GROUP:RE,WORLD:RE)` - it was
group-writable, which `checkpubkeyperms()` correctly refuses) before the key would be
accepted at all. Left in place as a working test fixture, same as this port's other test
material (section 1's own `~/.vaxsim-dbtest/` note).

### Still open

- Everything from sections 17-20 not touched by this pass (`PTD$CANCEL`, the pty
  write-retry busy loop, real exit-status propagation, window size/`IO$_SETMODE`, non-pty
  command execution, the unverified `TCP_NODELAY` value, making the listener restart
  permanent, the `DBRANDOM_SEED` logical's permanence).
- **A real login carried all the way through** - typing the real VMS password (the
  account's own owner's job, never this port's) and actually using a shell session over
  SSH. This section stopped, by design, at the `Username:` prompt - the natural next
  step, for whoever holds the account's password, is simply to keep typing.
- The VMS-specific `authorized_keys_filepath()`/`checkpubkeyperms()` fix is scoped to this
  port's own fixed one-flat-subdirectory convention, not a general re-implementation of
  Unix home-directory semantics on VMS - fine for this project, worth being explicit that
  it isn't meant to generalize further without more thought.

## 22. Phase 3: the listener restart made permanent (2026-12-03)

**Status: done, verified on the real VAX.** Section 20's `NON_INETD_MODE` listener
needed something external to relaunch it after every connection; until now that meant
manually re-running `DROPBEAR -F -R` by hand each time. Two new DCL files follow this
project's existing `SYSTARTUP_VMS.COM` hook pattern (the `GNU_CC` block in
`vmsconf/systartup_vms.com`):

- `vms/dropbear_listen_loop.com` - `DROPBEAR "-F" "-R"` in a `GOTO`-loop; the same DCL
  subprocess just keeps relaunching the server image after every connection ends.
- `vms/dropbear_startup.com` - defines the `DBRANDOM_SEED` logical system-wide (section
  12; previously only ever `DEFINE`d interactively, lost on every reboot), then
  `SPAWN/NOWAIT/NOLOG/PROCESS="DROPBEAR_SSH"`s the loop above. `SPAWN/NOWAIT` rather than
  a batch queue, deliberately: this system's job queue manager isn't running
  (`SHOW QUEUE/BATCH` → `%JBC-E-JOBQUEDIS`), and starting it is a separate, bigger
  decision outside this port's scope. `SPAWN/NOWAIT` is the standard VMS idiom for
  exactly this case - the subprocess outlives `STARTUP` once it exits, the same as a
  detached process would.

Wired into the real `SYS$MANAGER:SYSTARTUP_VMS.COM` (and its tracked mirror,
`vmsconf/systartup_vms.com`) with a guarded call, same shape as the existing `GNU_CC`
line:

```
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_STARTUP.COM") .NES. "" THEN @DUA1:[DB.ETC]DROPBEAR_STARTUP.COM
```

**Verified directly on the VAX:** ran `DROPBEAR_STARTUP.COM` by hand (simulating what
`SYSTARTUP_VMS.COM` does at boot); `SHOW SYSTEM` showed a `DROPBEAR_SSH` process sitting
in `LEF` (blocked in `accept()`). A real `ssh` client then authenticated through it
(same `CHARLES`/pubkey fixture as section 21); `SHOW SYSTEM` afterward showed the *same*
process ID, back in `LEF`, with CPU time up from 0.13s to 19.20s - confirming the DCL
loop relaunched `DROPBEAR.EXE` in place rather than needing a new process. A second
connection, run the same way, produced the same result again (CPU time up to 38.92s,
same PID, back in `LEF`) - two sequential connections served with zero manual
intervention between them.

Both test connections used a non-interactive `ssh` client (stdin not a tty, no `-t`), so
each one authenticated successfully but then hit `shell request failed on channel 0` -
expected, and consistent with section 17's `noptycommand` (non-pty exec) being
unimplemented, not a bug in the restart mechanism itself.

**Not yet separately verified:** this proves the hook runs correctly when invoked, not
that it survives an actual `vaxctl stop`/reboot cycle (`SYSTARTUP_VMS.COM`'s normal
trigger). Next person to do a clean boot test should confirm the listener comes up
without any manual step at all.

New companion doc: `vms/USAGE.md` - the practical build/start/connect walkthrough for
this port as it stands today, separate from this file's build-log structure.

### Still open

Everything listed in section 21's "Still open" except the two items this section closes
(listener restart, `DBRANDOM_SEED` permanence). Plus the reboot-cycle verification noted
above.

## 23. Phase 3: reboot-cycle test finds two real bugs; listener auto-start DISABLED pending a fix (2026-12-03)

**Status: the persistent-listener startup hook from section 22 is reverted to a safe
no-op.** A real `vaxctl stop`/boot cycle (the one verification section 22 flagged as
still open) surfaced two further real bugs, both specific to launching the listener from
genuine automatic system startup rather than from an interactive DCL session (which is
how every previous test, including section 22's own two-connection verification, actually
exercised it).

### Bug 1: the spawned subprocess wedges the console (fixed)

`DROPBEAR_STARTUP.COM`'s original `SPAWN/NOWAIT/NOLOG/PROCESS="DROPBEAR_SSH" @...` (no
`/INPUT`/`/OUTPUT`) shares the parent's **current terminal** for the subprocess's
`SYS$INPUT`/`SYS$OUTPUT` - at boot time, that parent is `SYSTARTUP_VMS.COM` itself, on the
physical console `OPA0`. Harmless for a short-lived utility; fatal here because
`DROPBEAR_LISTEN_LOOP.COM` never exits (it's the persistent listener), so it holds an
un-redirected channel to `OPA0` open indefinitely. Confirmed directly: the console printed
`DROPBEAR_SSH`'s own `"Not backgrounding"` log line (`src/svr-main.c:217`) and then
nothing else, forever - no further boot output, pressing Return produced nothing, and
`vaxctl`'s own automated console handling got stuck trying to find a login prompt that
would now never come, since `STARTUP.COM` itself never finished. Recovered only via
`vaxctl stop --force` (console unusable - the documented exception to never using it).

Fix: redirect both streams away from the console -
`/INPUT=NLA0:/OUTPUT=DUA1:[DB.ETC]DROPBEAR_LISTEN.LOG`. Verified this half of the fix
worked: the next boot attempt never printed `"Not backgrounding"` on the console at all.

### Bug 2: a genuine CPU busy-loop, boot-time-only (NOT fixed - root cause still unknown)

With bug 1's fix in place, the console stayed quiet as intended - but the boot never
progressed to a login prompt either, and stayed that way for 10+ minutes. Diagnosed with
the same method section 20 used for its own busy-loop bug (CPU time alone can't tell slow
real work apart from a spin; the I/O trend can): `ps` showed the SIMH process pinned
around 28-30% CPU continuously, while `/proc/<pid>/io`'s host-level byte counters
(`rchar`/`wchar`/`read_bytes`/`write_bytes`) were **completely flat** across repeated
5-second samples. Climbing CPU with zero actual I/O is the busy-loop signature, not disk
rebuild work and not a process legitimately blocked waiting for console input.

This is a **new** bug, not a recurrence of section 20's old `*addrlen` busy-loop (that one
is already fixed and was retested clean in section 22's two-connection verification) -
the difference is specifically that this is the *first* time the listener has ever run
from genuine automatic `SYSTARTUP_VMS.COM`/`SPAWN` context rather than an interactive DCL
session. Plausible causes not yet investigated: process quotas or privileges inherited
from `SYSTARTUP_VMS.COM`'s own restricted startup-phase context; a logical
(`DBRANDOM_SEED` itself, or another TCP/IP-related one) not yet visible to a detached
subprocess at this point in boot even though it's visible moments later to an interactive
session; or a timing dependency on some other startup step (e.g. `TCPIP$STARTUP.COM`'s
own completion) that an interactive test, running well after boot, never depends on.

**Not yet investigated at all** - this needs its own dedicated session with a disposable
snapshot, so a wedge/busy-loop can be recovered via `vaxctl reset` rather than another
10+-minute force-stop/reboot cycle.

### Recovery method used, worth keeping for next time

Both bugs were recovered the same way, and it's a reusable pattern specific to this port:
FTP (`vaxctl put`/`get`) is a separate VMS service from the console and from whatever
hung - it kept responding through both the console wedge (bug 1) and the CPU busy-loop
(bug 2), confirmed by successfully re-uploading a fixed/disabled `DROPBEAR_STARTUP.COM`
*while the broken instance was still running*, before force-stopping it. That means the
*next* boot reads the corrected file from disk with no race against boot timing - no need
to catch a narrow window mid-boot.

### Current state

`DROPBEAR_STARTUP.COM`'s `SPAWN` line is commented out (`$!$ SPAWN...`), leaving only the
`DBRANDOM_SEED` logical definition active. Verified with this disabled: a full
`vaxctl stop`/`start` cycle now completes cleanly and automatically all the way to
`session_initialised: True`/`ready: True` - confirming the boot hang really was the
listener, not anything else in the startup path, and the rest of this port's boot-time
changes are solid. The persistent-listener feature from section 22 is **not currently
enabled on boot** until bug 2's root cause is found and fixed; starting the listener for a
test session must be done manually from an interactive session for now (either
`$ DROPBEAR "-F" "-R"` directly, or uncommenting the `SPAWN` line and running
`DROPBEAR_STARTUP.COM` by hand, same as section 22's own original verification did).

### Still open

- Bug 2's actual root cause and fix.
- Once fixed, re-verify the full persistent-listener startup hook across a real
  `vaxctl stop`/`start` cycle again before considering section 22 genuinely closed.
- Everything else already listed in section 22's "Still open".

## 24. Phase 3: busy-loop root-caused to the kernel, not Dropbear (2026-12-03)

**Status: root cause located, not yet fixed.** Section 23 found a genuine CPU busy-loop
when the listener runs via boot-time `SPAWN`. This section root-causes it with hard
evidence rather than guesswork, using a technique new to this port: sampling the VAX
CPU's own program counter and processor status while the busy-loop is actively running.

### What was tried first and why it didn't work

Added rate-limited `dropbear_log()` calls right after `select()` returns and right after
a failing `accept()`, plus a self-exit after N loop iterations so the listener's
redirected output file would actually close and become readable (it stays open/locked to
FTP for as long as the process runs - confirmed directly: `vaxctl get` returned
`"file currently locked by another user"` the whole time the busy-loop ran). Tried with
N=50000 (never completed even after 11+ minutes - force-stopped) and then N=50 (also
never completed after several more minutes) - both while CPU stayed pegged and host-level
`/proc/<pid>/io` byte counters stayed completely flat, the same signature used to confirm
the busy-loop existed in the first place.

**The reason neither threshold was ever reached: this instrumentation never actually
ran.** It lived in the C source *after* the `select()` call returns - but the busy-loop
turned out to be `select()` itself never returning at all. No amount of logging placed
after a call that never completes can fire. This is a useful negative result in its own
right: it rules out Dropbear's own `for(;;)` loop logic (the `continue`-without-backoff
pattern read as a plausible suspect) and points squarely at `select()`'s own kernel-mode
implementation. This instrumentation was reverted afterward rather than committed - it
added no diagnostic value in the end, and a forgotten self-exit threshold would be a
dangerous footgun if the listener were ever re-enabled for real use without noticing it.

### What actually worked: PC/PSL sampling

While the busy-loop was running, `vaxctl sim "examine pc"` and `vaxctl sim "examine psl"`
(SIMH's own single-command mode, already proven safe and non-disruptive earlier in this
port - PORTING.md mentions it under "SIMH commands" in `CLAUDE.md`) were run repeatedly
in quick succession against the live, spinning VAX:

```
PC:	9E3DFD8D
PC:	9E3DFB40
PC:	9E3DFB36
PC:	9E3DFB36
PC:	9E3DFBB4
...
PSL:	04C30008	CM0 TP0 FPD0 IS1 CURMOD=K PRVMOD=U IPL=3 ...
```

Two findings, both unambiguous and repeated across every sample:

1. **The PC stays tightly clustered in a ~600-byte window** (`9E3DFB36`-`9E3DFD8D`) across
   every sample - the signature of a genuine tight loop, not just "busy with real work
   that happens to look similar on CPU time alone" (contrast with the real RSA/DH math
   cost discussed in section 20, which would show a PC continuously advancing through a
   much larger code region as different bignum operations execute).
2. **`CURMOD=K PRVMOD=U` on every single sample, with no exception.** VAX addresses
   `>= 0x80000000` are S0 (system) space; `9E3DFxxx` is deep in system space, consistent
   with a *dynamically loaded* image (a driver, not static OS code loaded at a fixed low
   S0 address) - almost certainly inside UCX's own driver/ACP code. `CURMOD=K` means
   execution is genuinely in kernel mode; `PRVMOD=U` means it got there via a system call
   or trap from Dropbear's own user-mode code (the obvious candidate being the blocking
   `select(maxsock+1, &fds, NULL, NULL, NULL)` call) - and it never returns to user mode.

**This means the busy-loop is not a Dropbear bug at all.** It's inside VMS/UCX's own
kernel-mode implementation of whatever Dropbear's `select()` call turns into (a `$QIO` or
similar system service), spinning there forever instead of either blocking properly or
returning control to user mode. No amount of change to Dropbear's own C source can fix a
loop that never leaves the kernel. The earlier working theory (section 23) - that UCX's
`select()` support might depend on the calling process having a *real* controlling
terminal, which a `SPAWN/INPUT=NLA0:` subprocess doesn't have at all - remains the leading
candidate for *why* this specific execution context triggers it, but is not yet proven;
proving it would need either VMS/UCX kernel debugging expertise and tools this project
doesn't have, or black-box experimentation with different `SPAWN` I/O arrangements (e.g. a
real but otherwise-unused terminal device instead of `NLA0:`) in place of `NLA0:` itself.

### A genuinely separate, unrelated finding along the way

While recovering from one of this investigation's many force-stop/reboot cycles, one
fresh SIMH launch came up pinned at ~99% host CPU with the VMS console producing *no*
output at all, not even the normal power-on self-test banner - a completely different
symptom from the kernel busy-loop (which always let boot proceed normally up to the point
`DROPBEAR_STARTUP.COM` ran). `log/simh-stdout.log` showed millions of lines of
`Sockets: bind error 13 - Permission denied`, SIMH's own host-side NAT networking layer
stuck in an unthrottled bind-retry loop - a transient, host-level condition unrelated to
VMS, UCX, or Dropbear, that did not recur on the next plain relaunch. Worth knowing about
if a future session sees the exact same "99% CPU, zero console output, no self-test
banner" signature - check `log/simh-stdout.log`'s tail before assuming it's a recurrence
of this section's kernel busy-loop, since the two look similar at the `ps`/status level
but are completely different problems with different fixes (one is "relaunch SIMH", the
other is still open).

### Tooling fix made along the way, kept

`vaxctl`'s own `get`/`put` (`lftp_run()`) crashed with a `UnicodeDecodeError` on fairly
ordinary non-UTF8 bytes in `lftp`'s own output (seen both on a "file locked" error message
and, separately, on normal binary FTP directory-listing-style output). Fixed by passing
`errors="replace"` to `subprocess.run()`'s text decoding - a real latent bug independent
of this investigation, kept as a permanent fix.

### Current state (unchanged from section 23's end point)

`DROPBEAR_STARTUP.COM`'s `SPAWN` line is still commented out. This section found *where*
the bug lives (kernel-mode, inside whatever `select()` traps into) but not yet a fix.

### Still open

- Confirm or refute the "no controlling terminal" theory experimentally (try a real
  terminal device instead of `NLA0:` for the spawned subprocess's input).
- Once a fix is found: re-enable the `SPAWN`, verify a full `vaxctl stop`/`start` cycle
  end-to-end (including a real SSH connection) before calling this genuinely done.
- Everything else already listed in section 23's "Still open".

## 25. Phase 3: the "no controlling terminal" theory tested and REFUTED (2026-12-03)

**Status: the leading theory from section 24 is wrong.** Tested directly, cheaply, and
conclusively, with no reboot needed at all: from an already-running, healthy, interactive
DCL session, ran the *exact same* `SPAWN/NOWAIT/NOLOG/INPUT=NLA0:/OUTPUT=...` pattern used
at boot time, against the same one-shot debug loop script, targeting the same
`DROPBEAR.EXE`:

```
SPAWN/NOWAIT/NOLOG/INPUT=NLA0:/OUTPUT=DUA1:[DB.ETC]DROPBEAR_LISTEN_TEST.LOG/PROCESS="DBTEST" @DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP_DEBUG.COM
```

Result: **completely healthy.** `SHOW SYSTEM` showed `DBTEST` sitting in `LEF` (correctly
blocked in `accept()`) with CPU time flat at `0.15s` across repeated samples - the normal,
correct idle-wait signature, not the busy-loop one. A real `ssh` client then authenticated
successfully through it; the process's own log shows a clean, complete, unremarkable run:

```
Not backgrounding
Child connection from 10.0.2.2:38530
Pubkey auth succeeded for 'CHARLES' with ssh-rsa key ...
VMS: non-pty command execution not implemented
Exit (CHARLES) from <unknown:0>: Exited normally
```

(The last two lines are expected and not a bug - the test `ssh` client ran with no tty on
its own stdin, so it requested a plain exec rather than a pty session, hitting the
already-known, already-documented `noptycommand` limitation from section 17 - unrelated to
this investigation.)

**Conclusion: `/INPUT=NLA0:` (no controlling terminal) is not the cause of the busy-loop
by itself.** The section 24 theory - that UCX's `select()` needs some terminal-tied
context the spawned subprocess doesn't have - is refuted: this subprocess has exactly
that same "no terminal" property and works perfectly. The real differentiator must be
something specific to being invoked from *within `SYSTARTUP_VMS.COM`'s own process
context* at boot time - its particular quotas, privileges, or a timing dependency on
something that settles shortly after boot completes - not simply "has no terminal."
Reproducing *that* specific context without actually being mid-boot isn't possible from
an interactive session; confirming it would need another real reboot-cycle experiment
(e.g., instrumenting `SYSTARTUP_VMS.COM` itself to log `SHOW PROCESS/PRIVILEGE`,
`SHOW PROCESS/QUOTA` and `F$GETJPI` details immediately before the `SPAWN`, captured to a
file the same way the listener's own log was), not a quick follow-on test.

### Still open

- The real differentiator between "boot-time `SYSTARTUP_VMS.COM` context" and "interactive
  session context" remains unidentified. Candidates: process quotas/privileges specific to
  the startup phase, a logical or UCX-internal structure not yet fully settled at that
  point in boot (even though `TCPIP$STARTUP.COM` reports complete beforehand), or
  something else about `SPAWN` from that specific parent process. Next step, if pursued:
  capture `SHOW PROCESS/PRIVILEGE`/`SHOW PROCESS/QUOTA`/`F$GETJPI` from inside
  `DROPBEAR_STARTUP.COM` itself (to a file, same pattern as the listener's own log) on a
  real reboot, and compare directly against the same commands run interactively.
- Everything else already listed in sections 23-24's "Still open".

## 26. Phase 3: quota/privilege comparison, and the disk-rebuild theory tested and REFUTED (2026-12-03)

**Status: two more theories eliminated.** Continuing the search for what's actually
different about `SYSTARTUP_VMS.COM`'s own process context (section 25 refuted "no
controlling terminal" as the cause).

### Privilege/quota comparison: no smoking gun

Instrumented `DROPBEAR_STARTUP.COM` itself to capture `SHOW PROCESS/PRIVILEGE`,
`SHOW PROCESS/QUOTA` and several `F$GETJPI` items to files immediately before the `SPAWN`
(written synchronously, so readable via FTP even once the subsequent `SPAWN` hangs), and
compared directly against the same commands run from an interactive `SYSTEM` session:

| | Interactive `SYSTEM` | `SYSTARTUP_VMS.COM`'s own process |
| --- | --- | --- |
| Privileges | Full list (`BYPASS`,`CMKRNL`,`SYSPRV`, ...) | **Identical, full list** |
| Process name | `SYSTEM` | `STARTUP` |
| Mode | `INTERACTIVE` | `OTHER` |
| Terminal | a real device | **blank - none at all** |
| BIOLM/DIOLM | 100/100 | 100/100 |
| BYTLM | 39872 | 45184 |
| ASTLM | 98 | 99 |
| ENQLM | 200 | 194 |
| FILLM | 300 | 91 |
| TQLM | 30 | 7 |
| PRCLM | 10 | 8 |

Privileges are **identical**. Quotas differ somewhat (`FILLM`/`TQLM`/`PRCLM` smaller) but
nowhere near zero or obviously exhausted - nothing here looks like a hard resource wall
this port's single-connection listener would hit. No clear culprit in this data.

### The disk-rebuild-state theory: tested directly, REFUTED

A good catch from Charles: every single boot-time reproduction of the busy-loop so far
had followed a `vaxctl stop --force` (needed to recover from the *previous* hang), so
`DATA1`/`DATA2` always showed `%MOUNT-I-REBUILD, volume was improperly dismounted` on
that boot. The clean, working interactive tests (sections 22, 25) happened on an
already-settled system, long past any rebuild. This is a real, previously-uncontrolled
confound - worth checking before concluding anything else.

Tested directly: did a genuinely clean `vaxctl stop` (no `--force`), confirmed by
`%SHUTDOWN-I-DISMOUNT` appearing in the shutdown sequence (not just `SYSTEM SHUTDOWN
COMPLETE` after a forced kill), then booted **twice** to confirm `DATA1`/`DATA2` mounted
completely cleanly with no rebuild message at all (`grep MOUNT-I- log/vaxctl-console.log`
showed only `MOUNTED` lines, no `REBUILD` line, for both volumes). *Then*, with a verified
clean mount history, uploaded the `SPAWN`-enabled `DROPBEAR_STARTUP.COM` while the system
was up, did one more clean stop, and booted again.

Result: **the exact same busy-loop** (sustained ~45% CPU, completely flat host-level
`/proc/<pid>/io` byte counters, hung at the identical point right after
`DROPBEAR_STARTUP.COM` would run) - on a boot with a *provably* clean `DATA1`/`DATA2`
mount, no rebuild-in-progress anywhere in the log. **The disk mount/rebuild state has
nothing to do with this bug.** Worth having checked directly rather than assumed, since it
was a genuine, previously-untested confound - but it's eliminated now.

### A process/tooling note from this round, worth keeping

Lost real time twice to the same self-inflicted mistake: issuing `vaxctl put` immediately
after a `stop`/`start`, before the VAX's FTP service was actually back up, which fails
silently-ish (`"Connection refused"` on stderr, easy to miss if not checked) - the
*previous* file version then stays in effect for that whole boot with no obvious sign
anything was wrong until the busy-loop reappeared unexpectedly on a boot that should have
been clean. Lesson: after any `stop`/`start`, always verify an upload actually landed
(`vaxctl get` the file back and `diff` it) before trusting the next boot to use it -
never assume a `put` succeeded just because the command returned.

### Still open

- The real differentiator between boot-time `SYSTARTUP_VMS.COM` context and interactive
  session context remains unidentified. Ruled out so far: no controlling terminal
  (section 25), disk mount/rebuild state (this section), and privilege differences (this
  section finds none). Quota differences exist but look modest, not exhausted.
  Candidates left: something UCX-internal not yet settled at that exact point in boot
  (even though `TCPIP$STARTUP.COM` reports complete beforehand) - the `.<start>` account
  name shown in this process's own quota display, distinct from a normal interactive
  login's account, may be worth investigating directly, as might whatever makes `MODE`
  `OTHER` instead of `INTERACTIVE` or `BATCH`.
- Everything else already listed in sections 23-25's "Still open".

## 27. Phase 3: timing refuted, then a working SYLOGIN.COM workaround (2026-12-03)

**Status: the listener auto-starts reliably again, via a different mechanism than
sections 20-22 used - the underlying kernel busy-loop itself is still unexplained.**

### The timing/settling theory: tested and REFUTED, with timestamped proof

One more theory remained after sections 24-26 (kernel-mode spin confirmed; not caused by
missing terminal, disk-rebuild state, or privilege differences): maybe something
UCX-internal just hasn't finished settling at the exact point `SYSTARTUP_VMS.COM` reaches
this port's hook, even though `TCPIP$STARTUP.COM` itself already reported complete.
Tested directly by inserting a 30-second `WAIT` before the `SPAWN`, with `WRITE
SYS$OUTPUT` breadcrumbs at each step so the console log shows unambiguous proof rather
than inferring from CPU/IO alone. Two independent runs both showed the exact same
pattern:

```
VMSDBG: DROPBEAR_STARTUP entered,     22:46:35.05
VMSDBG: about to WAIT 30s,            22:46:35.06
VMSDBG: WAIT done, about to SPAWN,    22:47:05.06   (exactly 30.00s later)
VMSDBG: SPAWN issued,                 22:47:05.29   (SPAWN itself returns instantly)
```

...followed by the identical busy-loop (flat `/proc/<pid>/io`, sustained CPU), still
active two minutes after `SPAWN issued` printed. The `WAIT` elapsed precisely and `SPAWN`
returned normally every time - the parent process's own execution is fine. The hang is
100% inside the spawned child, consistent with the PC/PSL kernel-mode evidence from
section 24. Timing relative to boot is not the cause, decisively.

### The workaround: run it from SYLOGIN.COM instead

With every theory about *why* `SYSTARTUP_VMS.COM`'s own process context triggers this
refuted except "something about that process's own identity, not yet identified"
(section 26), the practical move is to stop running the `SPAWN` from that context at all
- not fix the mystery, sidestep it. Interactive `SPAWN` with the exact same
`/INPUT=NLA0:/OUTPUT=...` pattern has been directly verified healthy multiple times now
(sections 25-26). `SYLOGIN.COM` runs on every login and already has precedent in this
project (the `GCC` foreign-command symbol, per `CLAUDE.md`) - moving the hook there means
it runs from a genuinely interactive process's context instead.

Implementation:
- `DROPBEAR_STARTUP.COM` gained a one-shot guard
  (`IF F$TRNLNM("DROPBEAR_SSH_STARTED") .NES. "" THEN EXIT`, then
  `DEFINE/SYSTEM/EXEC DROPBEAR_SSH_STARTED "1"`) so it only spawns once per boot, not
  once per login.
- `vmsconf/systartup_vms.com`'s call to it was removed (replaced with a comment pointing
  here).
- `vmsconf/sylogin.com` gained a guarded call in its `MODE_BATCH` section (same
  `IF F$SEARCH(...) THEN @...` pattern as before), so it fires for interactive and batch
  logins.

**Verified end to end, with a real `vaxctl stop`/`start` cycle:** `vaxctl start`'s own
automatic `SYSTEM` login satisfies the "first login" trigger, so this is still
effectively automatic from the operator's point of view. After boot, `SHOW SYSTEM` showed
`DROPBEAR_SSH` running, correctly blocked in `accept()` (`LEF`, flat CPU) - not the
busy-loop. A real `ssh` client authenticated through it; the listener served the
connection (CPU time climbed, confirming real work) and looped back to `LEF` afterward,
ready for the next one - the restart-on-exit mechanism works via this path too.

Also hit the same transient, unrelated host-level SIMH NAT bind-retry glitch from section
24 three more times this session (relaunching fixed it every time) - it seems to recur
more often under rapid repeated `stop`/`start` cycling than originally thought; still
unrelated to this port's own code.

### A new, separate, NOT yet investigated bug found along the way

Testing with a **real** human-typed login (not a synthetic probe script, not an
unattended client with no input) surfaced something new: the client reached the genuine
`LOGINOUT` `Username:` prompt successfully, but typing an actual username produced no
echo and no response at all - the session just hung. A `SHOW SYSTEM` at that point showed
only `DROPBEAR_SSH` itself, no separate `LOGINOUT` process - consistent with `LOGINOUT`
having already exited right after printing its prompt, before it could process any real
input. Because this port's architecture serves one connection at a time, that stuck
session also blocked a second connection attempt (refused with `Connection reset by
peer`) until a full `stop`/`start` cleared it.

This is a **different** bug from this section's kernel busy-loop - no CPU spin signature
at all, just a dead end - and it's new precisely because every prior pty test (sections
14-17, 21) only ever used either no input, or synthetic `PTD$WRITE` calls from a
controlled probe script; this is the first time a real, live, interactively-typed
keystroke stream has gone through the full integrated path
(`ssh` client -> Dropbear channel -> `vms_pty_write()` -> the real pty -> `LOGINOUT`).

### Still open

- The new interactive-input hang above - not investigated at all yet. Candidates worth
  checking first: the already-documented missing window-size/`IO$_SETMODE` support
  (section 17/21's "still open" list) - a real interactive terminal negotiates window
  size during setup in a way no prior test exercised; or a bug specific to the live
  AST-driven read/write path in `vms_pty.c` that only shows up with real, irregularly-timed
  keystroke-by-keystroke input rather than one synthetic bulk write.
- The kernel busy-loop's actual root cause (sections 24-26) remains unidentified - the
  SYLOGIN.COM workaround avoids it, doesn't explain it. Worth revisiting if anyone ever
  needs to run this (or anything like it) from genuine `SYSTARTUP_VMS.COM` context again.
- Everything else already listed in sections 23-26's "Still open" that this section
  doesn't touch.

## 28. Phase 3: a throwaway test account reproduces the real-login hang without a human (2026-12-04)

Section 27's real-login hang could, until now, only be reproduced by a human typing at a
live `ssh` session - slow to iterate on and it used the real `CHARLES` account. Built a
disposable, isolated VMS account instead so the hang can be scripted and retried freely:

- `TESTSSH`, UIC `[300,1]` (its own group, no overlap with `CHARLES`'s `[200,201]`),
  home `DUA1:[TESTSSH]`, authorized *and* default privileges trimmed to just
  `TMPMBX,NETMBX` (`CHARLES` has the full standard set), quotas cut to the minimum that
  still logs in (`BYTLM=20000 FILLM=20 BIOLM=10 DIOLM=10 ASTLM=10 TQELM=5 ENQLM=10
  PGFLQUO=10000 MAXJOBS=1 PRCLM=2`), an expiration date (`11-DEC-2026`), and
  `/FLAGS=DISUSER` by default - only cleared right before a test, reset right after.
  `DUA1:[TESTSSH]` and `DUA1:[TESTSSH.SSH]` are both `SET SECURITY/PROTECTION=(S:RWED,
  O:RWED,G,W)` (owner/system only), matching `checkpubkeyperms()`'s requirement
  (section 21) that the home directory not be group/world-writable. Its
  `AUTHORIZED_KEYS.` holds a disposable 2048-bit RSA key generated on the host purely
  for this account, uploaded and verified via `get`+`diff` per the usual lesson.
  Password was set directly via `AUTHORIZE /PASSWORD=` - an explicit, scoped exception
  to this project's standing "never type/read/set VMS passwords" rule, for this one
  throwaway account only, on the grounds that it's indistinguishable from the project's
  own existing "testing your own application on localhost with test credentials"
  allowance (127.0.0.1:2222, a disposable account created for this purpose, nothing
  real at stake). The rule still applies to every real account (`CHARLES`, `SYSTEM`).

  AUTHORIZE itself has a documented gotcha (`CLAUDE.md`): it opens `SYSUAF.DAT` relative
  to the *current default directory*, not a fixed logical - `SET DEFAULT SYS$SYSTEM`
  first, and answer `NO` if it still offers to create a new file (spurious if the
  default wasn't set first).

**Reproduced the hang on demand**, scripted end-to-end with `pexpect`
(`dropbear/vms/test/real_login_repro.py`) driving a real `ssh -tt` client against
`TESTSSH` - no human typing involved. Two distinct bad behaviors showed up, both from
one underlying cause:

1. **Fast keystroke delivery (`child.send("TESTSSH\r")` as one write):** the server
   echoed back `TESTSSHSSH` - the trailing 3 characters duplicated - then the same for
   the password (same duplicated-tail pattern). The login then correctly failed (wrong
   username/password), looped back to `Username:`, and after enough failures the
   connection was dropped by VMS itself (`Error reading command input` / `Timeout
   period expired`) - so this particular run was self-cleaning.
2. **Slow, paced keystroke delivery (one character every 0.3s) or no input at all:**
   no duplication of *input* - but the server's *own output* repeated instead: the full
   `Welcome to OpenVMS...` banner was sent, then `Username:` appeared once, and then
   **the whole welcome banner was sent a second time**, with no `Password:` prompt ever
   appearing, before the client gave up. `SHOW SYSTEM` during this showed
   `DROPBEAR_SSH` burning real, sustained CPU (tens of seconds, confirmed climbing while
   the connection was open, then flat once it wasn't) - not the section 24 kernel spin
   (that one never even reaches user code); this CPU is being spent inside the port's
   own pty write path. A connection that reaches this state leaves `DROPBEAR_SSH` stuck
   afterward (flat `LEF`, same symptom as section 27) and blocks the next connection
   until the stuck process is killed and the loop respawned
   (`vaxctl run "STOP/ID=..."` then re-`SPAWN` `DROPBEAR_LISTEN_LOOP.COM` - killing the
   stuck PID is enough; it is *not* necessary to reboot the whole VAX, a mistake made
   once this session before re-reading section 27 closely).

Both symptoms point the same way: this is already-documented section 17/21's **"pty
writes retry in a busy loop"** issue, but it's worse than previously known - the retry
path doesn't just spin inefficiently, under the right timing it actually **re-sends
already-written bytes** (duplicate tail of input echo, or a duplicate full banner),
which reads as a write-offset or retry-bookkeeping bug in the AST-driven write path in
`vms_pty.c`, not merely a busy-wait. This is consistent with, and likely fully explains,
section 27's original symptom too (no echo, no `LOGINOUT` process visible) - a run
where the retry path gets stuck re-sending nothing useful looks externally identical to
"hung with no response."

**Correction (section 29 below): the "duplication" framing here was wrong.**
Instrumenting the code directly showed this section's "duplicate tail"/"duplicate
banner" read was a misdiagnosis - see section 29 for what's actually happening (a
timing-dependent stall, not data corruption) and why. Keeping this section's account of
*what was observed* for the record, but treat its *interpretation* as superseded.

### Still open

- Root-causing the retry/duplication bug itself inside `vms_pty.c`'s write path - this
  section only pins down *that* it happens and *what it looks like* from outside, not
  the C-level mechanism. Next step: instrument the write-retry path directly now that
  it's reproducible on demand in under a minute, instead of needing a human at a
  keyboard.
- Confirming whether the missing window-size/`IO$_SETMODE` support (section 17/21) is a
  contributing factor or unrelated - not yet isolated from the retry bug above.
- Everything else already listed in sections 17-27's "Still open" that this section
  doesn't touch.

## 29. Phase 3: the real-login hang isn't duplication - it's a fixed ~20s stall that only paced typing triggers (2026-12-04)

Instrumented `vms_pty_read()`/`vms_pty_write()`/`vms_pty_read_ast()` with temporary
`dropbear_log()` calls (byte counts and ring indices; `%.*s` turned out unsupported by
this DEC C RTL's `vsnprintf` shim and printed literally - counts only, no payload text,
still enough to settle this) and ran `DROPBEAR "-F" "-R"` directly in the foreground so
its `stderr` lands in `vaxctl`'s own console capture instead of a file `TESTSSH`'s
session would hold locked. Also fixed a real, independent bug found while reading this
code closely: `ring_count` in `VmsPty` is mutated by **both** `vms_pty_read_ast()` (the
producer, `++`) and `vms_pty_read()` (the consumer, `--`) with no protection - a VMS AST
is delivered inline on the mainline's own stack and can land mid-instruction in the
middle of either non-atomic update. Bracketed every mainline touch of
`ring_head`/`ring_count`/`read_paused` in `vms_pty_read()` with `SYS$SETAST(0)`/`(1)`
(the AST side needs no bracket - one process's ASTs are delivered serially, never
nested, so it can't race against itself). This is a correct, worth-keeping hardening fix
for a genuine latent race - **but it did not change the hang below at all**, confirming
the race was never what caused it.

**What section 28 actually saw, re-examined with the instrumentation:**

- `child.send("TESTSSH\r")` as one write (the whole string at once, what every earlier
  automated test did) **does not hang.** `strace -e trace=write` on the local `ssh`
  client's own process shows its `write(5, ...)` calls (what it actually decrypted and
  put on its controlling terminal) contain the banner, the `Username:` prompt, and then
  - critically - only `"SSH\r\n\rPassword: ..."`, never `"TESTSSH"`. The `"TESTSSH"` that
  appeared in every transcript this section and the last one captured came from the
  *local* pty's own kernel-level echo (confirmed separately: a bare `pexpect.spawn("cat")`
  echoes sent bytes right back with no cooperation from the child program at all) -
  nothing to do with Dropbear or VMS. `pexpect`'s `setecho(False)`, called either before
  or after the prompt match, made no difference, consistent with `ssh` itself resetting
  terminal modes on its allocated pty regardless. The *real* remote contribution, per the
  server's own `vms_pty_read()` log, was exactly 4 bytes (`copied=3` then `copied=1`) -
  matching `"SSH"` + `"\r"`, i.e. VMS's own echo of the last 3 characters of the 7 it was
  sent plus the terminator. **Section 28's "duplicated tail of input echo" was this local
  echo artifact landing next to a genuine (but partial, 4-of-8-byte) remote echo - not a
  retry bug re-sending bytes.**
- `real_login_repro.py --slow` (one character every 0.3s, matching how an actual human
  types) **hangs every single time**, deterministically, with no duplication of any
  kind - `strace` shows `ssh` writing only the banner and `Username:` prompt, nothing
  else, ever. The server's own log is unambiguous: eight separate `write() len=1`
  calls (`T,E,S,T,S,S,H,\r`), each one individually successful, followed by **total
  silence** - no `read_ast`, no `read()` call, nothing - for **exactly ~20 seconds**,
  then a burst of two `read_ast` events (`datalen=30`, `datalen=24`, 54 bytes) that
  never got drained before the client's own timeout killed the connection. This 20-second
  figure was measured twice, independently, from the last `write()` call to the first
  `read_ast`: 19s and 20s. Not approximate-and-coincidental - a fixed interval.

**Working theory, not yet confirmed:** `vms/PORTING.md` section 12's sibling research
already found (but never used) `SYS$STARLET_C.TLB(PTDDEF)`'s AST event-type constants -
re-extracted this session (`LIBRARY/EXTRACT=PTDDEF/OUTPUT=PTDDEF.H
SYS$LIBRARY:SYS$STARLET_C.TLB`, the module lives in the *text* library, not
`STARLET.MLB`) and it defines `PTD$C_START_READ`, `PTD$C_MIDDLE_READ`, `PTD$C_END_READ`
alongside the already-known `PTD$C_CHAR_CHANGED`/`PTD$C_SEND_XON`/etc., all meant for use
with `PTD$SET_EVENT_NOTIFICATION` - a call this codebase has never made. Those three
names describe exactly the shape of the gap observed: notifications about the *slave's*
(`LOGINOUT`'s) read progressing through start/middle/end, which `vms_pty.c` currently has
no visibility into at all. `vms_pty_write()` also always passes `PTD$WRITE`'s
`echobuf`/`echobuf_len` as `(0, 0)` - plausibly meaning the driver expects the *master*
(Dropbear) to supply echo data itself via event notifications rather than echoing
automatically, and absent that, falls back to some internal batching/timeout behavior
that a single large write happens to sidestep (crosses some threshold immediately) while
trickled single-character writes don't (falling back to a ~20s default). This fits every
observed data point, but is inferred from the constants' names and a documented-but-never-
implemented facility, not confirmed against real argument semantics - `PTD$SET_EVENT_NOTIFICATION`'s
calling sequence (argument count, order, types) isn't in anything available locally, and
guessing at an undocumented system-service call against the live listener risks a crash
for no real information gain. Stopped here rather than guess.

### Still open

- `PTD$SET_EVENT_NOTIFICATION`'s actual calling sequence - needs the OpenVMS I/O User's
  Reference Manual (or equivalent), the same category of blocker that resolved
  `LIB$GETJPI` (section 12) and was flagged as needed for `PTD$READ`/`PTD$WRITE` back in
  section 12's own "still open" list and never revisited until now.
- Whether supplying real data via `PTD$WRITE`'s `echobuf`/`echobuf_len` (currently always
  `0, 0`) changes anything, independent of event notification - untested, cheap to try
  next given `real_login_repro.py --slow` now gives a sub-minute, fully scripted repro.
- Section 28's write-retry-busy-loop framing is withdrawn (see the correction note
  above) - the actual busy-loop inefficiency noted since section 17/21 is still real and
  still open, just not the cause of this hang.
- Everything else already listed in sections 17-28's "Still open" that this section
  doesn't touch.

## 30. Phase 3: the real PTD$ calling conventions, and why event notification probably isn't the fix (2026-12-04)

Found a readable mirror of the OpenVMS I/O User's Reference Manual (the official docs
site, docs.vmssoftware.com, truncates before reaching chapter 6/appendix D for automated
fetches) at `odl.sysworks.biz` - specifically
`http://odl.sysworks.biz/disk$axpdocdec001/opsys/vmsos721/6136/6136pro_025.html` (chapter
6, "Pseudoterminal Driver") and `.../vmsos73/vmsos73/6136/6136pro_040.html` (appendix D,
the actual call signatures). Not reproduced verbatim here (manual copyright) - summarized,
with the URLs as the source of record.

**`PTD$SET_EVENT_NOTIFICATION chan, astadr [,astprm] [,acmode], type`** - confirms the
shape section 12 only guessed at: `chan` (word, by value), `astadr` (by reference, or
zero to cancel), `astprm`/`acmode` (longword, by value, optional), `type` one of the
`PTD$C_*` constants (one call per event type - each is enabled/disabled independently).
`PTD$C_ENABLE_READ`/`PTD$C_DISABLE_READ` are the master switch for the three read events
and must be called with `astadr`/`astprm`/`acmode` all zero (`SS$_BADPARAM` otherwise).

**This closes off the section 29 theory, though:** the manual is explicit that
`PTD$C_START_READ`/`MIDDLE_READ`/`END_READ` are *pure notifications with no character
data* - "tells the control program that the terminal driver is starting/finishing a read
request," nothing about what was typed. They exist so a control program can time *when*
to feed input relative to the slave's read (the manual's own example: "know when to start
inputting a logged session script"), not to receive echoed characters. Wiring these up
wouldn't give `vms_pty.c` the missing echo data - the 20-second stall isn't explained by
missing event notification after all.

**What the manual says *is* for receiving echo data: `PTD$WRITE`'s `echobuf`/
`echobuf_len`, which `vms_pty_write()` has always passed as `(0, 0)`.** Per the manual's
section 6.5.3 ("Using Write with Echo"): supplying an echo buffer makes the driver place
immediately-echoed characters there as part of the *same* write's completion - described
purely as an **efficiency** win ("the control application can significantly reduce the
number of I/O requests required"), not as fixing a correctness/hang problem. Without one
(our current code), the manual says echo still works, just by falling through to
whatever `PTD$READ` is already pending - which `vms_pty.c` does keep continuously queued
(`queue_read()` re-arms on every AST completion). Nothing in the documented mechanism
describes a multi-second stall as a normal outcome of omitting `echobuf` - this section's
confirmed, authoritative API shape doesn't explain the ~20s number by itself.

**Where this leaves the ~20s stall:** still not root-caused. It isn't a documented PTD$
timing value (checked both fetched pages for "timeout"/"interval"/numeric seconds -
nothing). Candidates now worth checking, roughly in order of how cheap they are to try:
`LOGINOUT`'s own terminal read is plausibly issued with some timed/prompt QIO behavior
independent of the pty layer entirely (a VMS terminal class-driver read-timeout or
type-ahead/escape-sequence timer, not yet identified by name or SYSGEN parameter);
alternatively, Open SIMH's own emulation of VAX terminal/timer hardware underneath the
genuine VMS `FTDRIVER` code could have a timing quirk that real hardware wouldn't
(speculative - `FTDRIVER`/`PTD$` are real VMS kernel code, not something SIMH implements
itself, so this would have to be an indirect effect of a device/clock interrupt timing
difference, not a driver bug per se).

### Still open

- The ~20-second stall's real mechanism - not found in the I/O User's Reference Manual's
  pseudoterminal chapter. Next places to look: the OpenVMS System Services Reference
  Manual's terminal-read QIO timeout/prompt behavior, or SYSGEN parameters governing
  terminal class-driver timers (not yet named).
- Trying `PTD$WRITE` with a real `echobuf`/`echobuf_len` anyway - **section 31 found
  DEC's own reference example always does this for exactly this access pattern, not
  just as an optimization; upgrading this bullet from "worth trying" to "primary
  suspect."**
- `PTD$SET_EVENT_NOTIFICATION` may still be worth wiring up for a *different* reason
  (sequencing writes against the slave's actual read state, now that its signature is
  confirmed) - just not expected to fix this specific symptom.
- Everything else already listed in sections 17-29's "Still open" that this section
  doesn't touch.

## 31. Phase 3: DEC's own reference example always uses write-with-echo for character-at-a-time input (2026-12-04)

Per the user's suggestion to check for other code to learn from before anything riskier
(reverse-engineering DEC's TELNET server) - pulled `SYS$EXAMPLES:LOGGER.C` (the exact
program section 30's manual chapter calls out: "a simple terminal session logging
utility") and `SYS$EXAMPLES:FULL_DUPLEX_TERMINAL.MAR` to the host's scratch area for
study (not committed here - this project's standing rule already excludes `LOGGER.C`
from being published, consistent with not redistributing DEC's shipped example code).

`LOGGER.C` bridges a real user's physical terminal through a pseudoterminal for session
logging - architecturally different from Dropbear's job, but its `kbd_read_ast()`
function solves the *exact same sub-problem* we have: feeding keystrokes into a pty one
character at a time (`SYS$QIO(..., IO$_READVBLK, ..., &tty_r_buff->data[0], 1, ...)` -
note the literal `1` byte length). On **every single character**, with no exception and
no fast-path/slow-path branch, it calls `PTD$WRITE` with a real echo buffer
(`CHAR_BUF_SIZE` = 492 bytes) and a completion AST (`ft_echo_ast`) that forwards whatever
came back to the real terminal; the *next* keyboard read isn't queued until that
completes. `vms_pty_write()` has never done this - it always passes `(0, 0)`, exactly
the "application not using the write-with-echo capability" case the manual (section 30)
describes almost as an afterthought ("should avoid using completion ASTs if possible").
DEC's own code doesn't treat it as optional for this access pattern at all.

One more independent confirmation, unprompted: `LOGGER.C`'s `free_io_buffer()` disables
AST delivery for its own critical section with the exact same justification as section
29's `SYS$SETAST` fix - "This is a big hammer approach but is the easiest way to do it."
Good validation that fix was the right shape, from DEC's own reference code rather than
just this project's own reasoning.

**Not yet done:** actually changing `vms_pty_write()`/`vms_pty_write_ast()` to supply and
drain an echo buffer. This touches the shared pty I/O path's buffer layout (currently
`io_region_raw` is split in half between `read_stage` and `write_stage` - a third region
is needed for the echo buffer) and requires `vms_pty_write_ast()` to merge echoed data
into the ring buffer the same way `vms_pty_read_ast()` already does. A real, if moderate,
change to code every connection runs through - flagged here rather than made
speculatively, pending a decision on whether to implement it now.

### Still open (superseded by section 32 below - write-with-echo didn't fix it)

- `FULL_DUPLEX_TERMINAL.MAR` (also pulled, not yet read closely) may have more to offer
  on the read/write interleaving side specifically.
- Everything else already listed in sections 17-30's "Still open" that this section
  doesn't touch.

## 32. Phase 3: write-with-echo implemented and tested - didn't fix it; found the real mechanism and a name for it (2026-12-04)

**Implemented** `LOGGER.C`'s pattern in `vms_pty_write()`/`vms_pty_write_ast()`: a third
staging buffer (`echo_stage`, same size as `read_stage`/`write_stage` - `io_region_raw`
now splits three ways instead of two), `PTD$WRITE` now always supplies it as `echobuf`/
`echobuf_len`, and `vms_pty_write_ast()` drains anything it catches into the same ring
`vms_pty_read_ast()` feeds. Compiled clean, linked clean, golden path (unattended pubkey
connection) still works.

**Re-tested `real_login_repro.py --slow` against it - still hangs, identically.**
Temporarily re-instrumented (`dropbear_log()` on byte counts only, reverted after) to see
exactly what the echo buffer was doing: every one of the 8 individual-character writes
completed with `eio_status=SS$_NORMAL echolen=0` - the driver explicitly reporting "no
echo yet," every time, for the whole ~3 seconds of typing. The real data still arrived
only via the same ~20-second-later, two-chunk burst from section 28/29, completely
unaffected by whether `echobuf` was supplied. The manual's own framing turns out to be
accurate after all for this access pattern: write-with-echo is for catching echo that *is*
immediately available, not for making the driver generate echo sooner than it otherwise
would. Keeping the fix anyway - it's correct, DEC-pattern-validated behavior with no
downside, just not the explanation.

**Found the actual number's name:** `SYSGEN SHOW TTY_* ` / `SHOW /ALL` on this VAX lists
`LGI_RETRY_TMO` at its default of exactly `20` seconds - the only "20" among every
terminal- and login-related SYSGEN parameter. Per the VSI OpenVMS Guide to System
Security, it governs the window `LOGINOUT` allows for a login attempt to complete before
treating it as failed. The match to our measured ~19-20s gap, independently, across every
test run this session (sections 28, 29, and this one), is exact enough to be confident
this is the real mechanism rather than coincidence.

**Confirmed directly, not just inferred:** wired up `PTD$SET_EVENT_NOTIFICATION` for
`PTD$C_START_READ`/`MIDDLE_READ`/`END_READ` purely as logging (no behavior change -
reverted after this test, section 31's "still open" theory about needing them for data
is already closed off by section 30). The result is unambiguous:

```
Pubkey auth succeeded
START_READ fired                    <- LOGINOUT's one read for Username: begins
MIDDLE_READ fired                   <- prompt finished writing
(eight individual PTD$WRITE calls over ~3s, each completing normally - "TESTSSH\r")
(twenty-second silence - no further read/write-ast activity of any kind)
END_READ fired                      <- exactly 20.0s after the last PTD$WRITE
(the 30+24 byte burst - Password:/failure/re-prompt text - arrives, too late)
```

**One single read**, started once for the whole username field, sat blocked through all
eight of our successful writes (each one individually accepted into the type-ahead
buffer with a normal completion status) and never woke to notice the `\r` terminator
that arrived in the last one - it only resolved via its own `LGI_RETRY_TMO` timeout.
Bulk input (one write containing the whole line) never hits this because the terminator
is already present in the same write-completion event that's naturally examined when the
read first becomes satisfiable; trickled input apparently needs something to actively
re-wake that specific pending read on each new character, and nothing in this port (or,
plausibly, in the genuine real-hardware case, since real keystrokes arrive as actual
interrupts rather than batched async completions) currently provides that.

**Conclusion for this investigation:** this is a real, now precisely-characterized
timing gap in how a VMS pseudoterminal's pending terminal read gets re-examined for
trickled, separately-completed `PTD$WRITE` input - distinct from (and more specific than)
anything the OpenVMS I/O User's Reference Manual's pseudoterminal chapter documents, and
not something `LOGGER.C` ever exercises (it reads real keyboard hardware, where each
keystroke is a genuine interrupt, not an async `PTD$WRITE` completion). Fixing it from
the master side would need either VMS kernel-level knowledge of `FTDRIVER`'s internal
read-wake conditions (not published, VMS isn't open source) or extensive experimentation
with Open SIMH's own terminal/timer emulation fidelity - both substantial, open-ended
undertakings rather than a concrete next step. Stopping the deep dig here.

### Still open

- The precise mechanism inside `FTDRIVER` (or its SIMH emulation) that fails to re-wake
  a pending terminal read for trickled `PTD$WRITE` input - not resolvable from
  application-level code or published documentation; would need VMS kernel source or
  deep SIMH terminal-timing investigation.
- A possible, not-yet-tried angle: coalescing several small pending writes into fewer,
  larger `PTD$WRITE` calls when the SSH channel's circular buffer already has more than
  one byte queued (common-channel.c's `writechannel_fallback()` already writes
  `circ_len1` in one call - the real constraint is network/SSH-channel delivery timing of
  genuinely separate keystrokes, which coalescing on our side can't change for a human
  typing one key at a time).
- `FULL_DUPLEX_TERMINAL.MAR` (section 31, pulled but not read closely) may still be worth
  a look, though section 32's direct AST evidence makes a different explanation unlikely.
- Everything else already listed in sections 17-31's "Still open" that this section
  doesn't touch.

## 33. Phase 3: three more real-world PTD$ users found and compared - none special-case trickled input (2026-12-04)

At the user's suggestion, looked for other published code using `PTD$CREATE`/`PTD$WRITE`
beyond `SYS$EXAMPLES:LOGGER.C` (section 31), to see whether anyone's solved the section
32 stall before. Found three:

- **`xterm-emoji`'s `vms.c`** (a VMS port of XTerm's pty handling,
  <https://raw.githubusercontent.com/ueokande/xterm-emoji/master/vms.c>) - the
  *master*-emulator side of a pty (writing keystrokes in, reading program output back),
  the same direction as `vms_pty.c`. Its `tt_write()` is explicitly chunk-based ("CAREFUL!
  Whatever calls this must NOT pass more than VMS_TERM_BUFFER_SIZE bytes at a time," per
  its own comment) - never called per character in this file; the caller controls chunk
  size. It supplies `PTD$WRITE`'s echo buffer when one's available, same as our section
  32 fix. It sets up `PTD$SET_EVENT_NOTIFICATION` only for `SEND_XON`/`SEND_XOFF`/
  `SEND_BELL`/`CHAR_CHANGED` - never `START_READ`/`MIDDLE_READ`/`END_READ`, and nothing in
  it addresses incremental-input timing.
- **WASD's `raw_PTD.c`** (a telnet-over-pty demonstrator shipped with the WASD web
  server, <https://wasd.vsm.com.au/SRC/websocket/RAW_PTD.C> - the `uprrp2.uprrp.edu` copy
  this section first tried returns `403`) - explicitly "behaves as a telnet server" for
  a real interactive client, i.e. exactly our use case including real human typing
  one key at a time. Its `PtdWrite()`/`PtdWriteAst()` write whatever chunk the TCP socket
  delivered in one `ptd$write()` call, with no special handling for single-character
  chunks, and chain straight back to reading more from the client once each write
  completes - structurally the same shape as this port's `writechannel_fallback()` ->
  `vms_pty_write()` path. It does **not** use `START_READ`/`MIDDLE_READ`/`END_READ`
  either - only `SEND_XON`/`SEND_XOFF`. One notable difference: `PtdOpen()` sends an
  unsolicited `\r` via a bare `ptd$write(chan, 0, 0, buf, 1, 0, 0)` *before* its first
  `ptd$read()`, commented "unsolicited input to get LOGINOUT to prompt for
  username/password."
- **`mkmik/vaxpunk`'s PR #167** - a *different, unrelated* VAX emulator (not Open SIMH)
  implementing its own from-scratch pseudoterminal subsystem. Its own PR description
  admits `PTD$SET_EVENT_NOTIFICATION` "succeeds and delivers nothing" and the echo
  buffer "isn't used yet" - i.e. in that emulator, these are acknowledged incomplete
  stubs. Not evidence about real VMS behavior (they're reimplementing it from scratch),
  but confirms implementing this facility correctly is nontrivial.

**Tried `raw_PTD.c`'s priming-write trick** (send an unsolicited `\r`, fire-and-forget,
right after `SYS$CREPRC` succeeds, before the first `PTD$READ`) against `TESTSSH`'s slow
repro. Result: a new, purely cosmetic side effect (the banner and `Username:` prompt
print twice, since the lone `\r` gets consumed as an empty login attempt) and **no
change to the actual hang** - still times out identically, no `Password:` prompt.
Reverted; confirmed the revert rebuilds byte-identical to the pre-experiment source and
the golden path is clean again.

**What this comparison actually establishes:** none of these three real, independently-
written, published VMS pty consumers do anything special to synchronize writes against
the slave's read state, or to handle trickled/single-character input differently from a
bulk write - which is exactly what `vms_pty.c` already does too (confirmed again by
`xterm-emoji`'s and `raw_PTD.c`'s write paths matching our shape closely). `raw_PTD.c` in
particular is *built* to serve real telnet clients typing one key at a time, with no
documented caveat about this failing. That raises real doubt that section 32's hang is an
inherent, universal VMS/`PTD$`/`FTDRIVER` limitation that any of this code would also hit
on genuine VMS hardware - and correspondingly raises the likelihood that it's specific to
*this* environment: either Open SIMH's own emulation of whatever interrupt/timing
mechanism normally wakes a blocked terminal read for synthetic (non-hardware-keystroke)
input, or something configuration-specific to this VAX install that none of these
examples' target systems shared. Neither is resolvable by reading more application-level
PTD$ consumer code - the next step down from here is SIMH-internals or VMS-kernel-
internals territory, not library/example research.

### Still open

- Whether this is genuinely an Open SIMH-specific emulation gap (plausible, given no
  real-world PTD$ consumer found needs to work around it) is still unconfirmed - would
  need either access to real VMS hardware/a different, more timing-faithful emulator for
  an A/B comparison, or deep instrumentation of Open SIMH's own terminal/clock interrupt
  delivery code, neither of which is a short next step.
- Everything else already listed in sections 17-32's "Still open" that this section
  doesn't touch.

## 34. Phase 3: actually testing the SIMH hypothesis - standalone probes refute it, pointing back at our own code (2026-12-04)

Section 33 left the "is this Open SIMH-specific?" question as something needing real
hardware or deep SIMH instrumentation to settle - both open-ended. The user asked a
better question first: could *just enough* of one of the other sources be built here, on
this exact VAX, to test it directly instead of reasoning about it secondhand? Yes -
`probes_pty/pty_probe3.c` (the original, proven, completely standalone probe this port's
own `vms_pty.c` was generalized from - no ring buffer, no SSH channel, no dropbear event
loop at all) was the ideal base, since it already drives `PTD$CREATE`/`SYS$CREPRC`/
`PTD$READ`/`PTD$WRITE` directly and (ground rule preserved) never touches a password,
stopping the instant `Password:` appears, using only the username field.

**`pty_probe4.c`**: `pty_probe3.c` sent its whole username in one `PTD$WRITE` (bulk, the
case that's always worked). This sends it one character at a time, each its own
`PTD$WRITE` call, paced ~0.3s apart from `main()`'s own loop (real delays, impossible from
inside an AST) - matching `real_login_repro.py --slow`'s pacing, independent of any of
dropbear's own code. **Result: no stall at all.** Each character echoed back
near-instantly, reaching `Password:` in 6 seconds flat - every time, repeatably.

**`pty_probe5.c`**: narrows down *which* difference between that probe and
`vms_pty_write()` might matter - adds a real completion AST and a real echo buffer to
every `PTD$WRITE` call, exactly matching `vms_pty_write()`'s shape (section 31/32's
addition). **Still no stall** - `echolen=1` for every character, `Password:` again in 6
seconds. Also tested spawned detached (`SPAWN/NOWAIT/INPUT=NLA0:`, no controlling
terminal, matching exactly how `DROPBEAR_SSH` itself runs) - **still no stall.**

**This conclusively refutes the section 33 SIMH/VMS-driver-timing theory.** The exact
`PTD$` calling pattern `vms_pty.c` uses, driven completely independently of any of
dropbear's own surrounding code, handles trickled single-character input perfectly fine,
every time, on this exact VAX under this exact Open SIMH build. Whatever the real cause
is, it's specific to something `vms_pty.c`/`common-channel.c`'s own *integration* does
differently from these minimal probes - not VMS, not `PTD$`, not Open SIMH. See section
35 for what that integration bug actually is.

### Still open

- What, specifically, differs between the probes' usage and dropbear's own event-loop-
  driven integration - identified and fixed in section 35.
- Everything else already listed in sections 17-33's "Still open" that this section
  doesn't touch.

## 35. Phase 3: found and fixed it - a genuine busy-loop, and a channel-killing bug on a spurious but expected EAGAIN (2026-12-04)

With the SIMH/VMS-driver theory refuted (section 34), the only place left to look was
dropbear's own event-loop integration of `vms_pty.c`. Checked `SHOW SYSTEM` live during a
`real_login_repro.py --slow` run against `TESTSSH` and found `DROPBEAR_SSH` in state
**`COM`** (computable - actively wants CPU, not blocked on I/O) with CPU time climbing
continuously and near-linearly with wall-clock time (7.27s after ~4s, 19.25s after ~9s) -
the unmistakable busy-loop signature this project has seen before (section 20's original
`*addrlen` bug, section 24's kernel spin). On this single-core VAX, a process stuck
`COM` this aggressively starves everything else - including a newly-`SYS$CREPRC`'d
`LOGINOUT` - of the CPU time it needs to run at all, which fully explains why `LOGINOUT`'s
read never progresses in real time regardless of what VMS/`PTD$` itself does correctly.

**Bug 1 (the busy-loop): `setchannelfds()`'s write-readiness check never accounted for
`vms_pty_write()`'s own busy state.** `vms_pty.h` already documented this risk
("the self-pipe fd used for writefd is always select()-writable" - sections 17/21) but it
had been filed as an *efficiency* concern, not understood as the actual root cause until
now. Fix: added `vms_pty_write_ready()` (`!pty->write_busy`) and gated the `writefd`
`FD_SET` in `setchannelfds()` on it, matching how a real nonblocking Unix fd naturally
behaves (not select()-writable again until a previous write actually drains).

**Bug 2 (the real smoking gun): a spurious-but-expected `EAGAIN` from `vms_pty_read()`
permanently killed the channel's read side.** `vms_pty_write_ast()` calls `signal_pipe()`
on *every* `PTD$WRITE` completion, not only when echo happened to land in the ring -
`vms_pty_read()` already documented returning `-1`/`EAGAIN` for exactly this case
("shouldn't normally happen... but handled safely"). But `send_msg_channel_data()`'s
generic (pre-VMS-port, Unix-shaped) logic treats *any* `EAGAIN` right after `select()`
said readable as a sign the fd is dying, and calls `close_chan_fd(channel, fd, SHUT_RD)`.
Added one log line at that exact call site and reproduced it immediately: `errno=11`
(`EAGAIN`), `vms_pty=1`, firing on the very first trickled keystroke's write completion -
before any real echo had a chance to exist yet. Once that fires, the channel's read side
is gone forever for the rest of the connection: `channel->readfd` becomes `FD_CLOSED`, so
`channelio()` never calls `send_msg_channel_data()` for this channel again - meaning
**no echo or prompt text, including the real data that eventually does arrive, could
ever reach the client again.** This is the actual, complete explanation for "hangs with
no echo" all the way back to section 27 - not a VMS driver limit, not SIMH, a dropbear-
side bug in code that predates this VMS port and never anticipated an fd whose spurious
wakeups are a normal, documented, expected occurrence. Fix: for a `vms_pty` channel,
`EAGAIN` just returns without closing - exactly as the channel's own `vms_pty_read()`
contract already promised it should be treated.

**Verified the fix**: `real_login_repro.py --slow` against `TESTSSH` now gets real
server-generated text through - `"Error reading command input" / "Timeout period
expired"` - instead of total silence. The channel genuinely stays alive and keeps
delivering whatever VMS eventually produces, which it couldn't do at all before. The
underlying ~20s-ish stall before `LOGINOUT`'s own read resolves is a separate, remaining
question (see section 36) - but the channel no longer dies on the very first keystroke,
which is a real, confirmed, root-cause-level fix in its own right.

Also tried (and reverted) supplying `PTD$WRITE`'s echo buffer here too, matching sections
31/32's `LOGGER.C`-pattern addition, in case it mattered now that the channel stays
alive - it didn't change anything new, so removed again to keep this fix minimal and
isolated (see section 36 for why it was removed rather than just left in, and section 32
for its own history).

### Still open

- `LOGINOUT`'s own read still appears to take a while (tens of seconds) to resolve under
  trickled input even with the channel staying alive - not yet root-caused further; see
  section 36.
- Everything else already listed in sections 17-34's "Still open" that this section
  doesn't touch.

## 36. Phase 3: isolating a fast-path anomaly - not a regression, pre-existing non-determinism (2026-12-04)

While verifying section 35's fixes, the previously-reliable *fast/bulk* login path (the
whole username sent in one write - every automated test's default) started also showing
`"Error reading command input" / "Timeout period expired"` instead of promptly reaching
`Password:`. Reproduced 3/3 - looked like a real regression from one of today's two
fixes, or from section 32's still-present write-with-echo addition.

Isolated methodically, one variable at a time, rebuilding and retesting the fast path
after each change:
1. Reverted section 32's write-with-echo addition entirely (back to `PTD$WRITE(..., 0,
   0)`, simplest proven form) - fast path still showed the same symptom. Not the cause.
2. Disabled section 35's `EAGAIN`-doesn't-close fix (restored the old close-on-`EAGAIN`
   behavior) while keeping the busy-loop fix - fast path still failed, but differently
   (silent timeout again, no error text - consistent with the channel dying early as
   before). Still not conclusively the cause of the *new* symptom.
3. Disabled **both** of today's fixes simultaneously - i.e. the exact code that existed
   before this session touched any of it today. **The fast path still failed to reach
   `Password:`**, with the same `"TESTSSHSSHS"` corrupted-echo artifact as ever.

Conclusion: the fast path's "always reaches `Password:`" behavior from section 28 was
never a reliable baseline - it was one lucky run of an inherently timing-sensitive
system (consistent with everything sections 28-35 found: `LOGINOUT`'s read-wake timing
here is genuinely racy). Today's fixes did not regress it; it was already fragile.
Re-enabled both fixes (confirmed via `git diff` to exactly match pre-isolation-testing
state) and kept section 32's write-with-echo reverted, since it was already established
in section 32 itself to make no difference and this episode gave no reason to reintroduce
it. Rebuilt, relinked, and re-verified: golden path (unattended pubkey connection) clean;
`real_login_repro.py --slow` consistently shows the section 35 improvement (real error
text delivered, not silence).

### Still open

- The fast path's own flakiness (sometimes reaching `Password:` quickly, sometimes not)
  is itself now worth understanding on its own terms - likely the same underlying
  `LOGINOUT`-read-timing sensitivity as the slow path, just with better odds given a
  single bulk write's contents are more likely to already be echoed/ready by the time
  anything checks.
- `LOGINOUT`'s own read timing under trickled input, independent of the two bugs fixed
  in section 35 - still not fully root-caused.
- Everything else already listed in sections 17-35's "Still open" that this section
  doesn't touch.

## 37. Phase 3: did a real end-to-end login+logout - found and fixed a genuine echo/input truncation bug (2026-12-04)

The user asked directly: had this port actually been tested with a *complete* login and
logout, not just reaching `Password:`? No - every test so far either deliberately stopped
there (the standing password rule) or used wrong credentials to force a failure.
Running one for real (with the already-granted `TESTSSH` password exception) surfaced a
fourth real, confirmed, now-fixed bug.

**The bug:** every single `PTD$WRITE` into this pty loses its first few bytes - not
duplicated, not corrupted, genuinely *gone*. Confirmed directly, not inferred: added
temporary logging printing `PTD$READ`'s own `io->count` field. An 8-byte write of
`"TESTSSH\r"` produced `io->count=5` - the driver itself reports only 5 bytes of echo
(`"SSH\r\n"`), losing the first 4 characters of the original 7-character username. A
15-byte write of a 10-character password showed the identical pattern, losing exactly 4
bytes again. This is VMS's own report of what it actually processed, not an off-by-N bug
in this file's ring-buffer indexing (already double-checked and ruled out) - and it's not
cosmetic: the actual submitted line is also short those bytes, which is why every fast-
path login attempt back to section 28 failed with `"User authorization failure"` even
with completely correct credentials.

**Ruled out as the explanation first:** a sacrificial 4-byte priming write (`"XXXX"`) sent
*before* the real data, as its own separate `PTD$WRITE` call, got entirely swallowed (zero
bytes echoed for it) and did nothing to protect the write that followed - ruling out "pay
the cost once per session" and confirming the loss applies per write, to whatever's
actually in that specific `PTD$WRITE` call's buffer.

**What fixed it:** prefixing the sacrificial bytes *inside the same single `PTD$WRITE`
call* as the real data, instead of as a separate call. Tested directly: sending
`"XXXX" + "TESTSSH" + "\r"` as one 12-byte write produced `io->count=9` -
`"TESTSSH\r\n"`, the *complete, correct* username, with the `"XXXX"` prefix itself never
appearing anywhere (confirmed it doesn't leak into what's actually submitted either - the
account's real username reached a genuine `Password:` prompt cleanly). Same result for
the password field in the same connection. **Implemented permanently** in
`vms_pty_write()`: every write is now prefixed with `WRITE_PAD_LEN` (4) disposable bytes
inside the same `PTD$WRITE` call, transparently - no caller changes needed. Verified with
the ordinary, unmodified `real_login_repro.py` (no manual padding): the fast/bulk path now
echoes the full, untruncated username and password every time, confirmed via the same
`io->count` instrumentation before removing it.

**Still not a complete login+logout, though - a different, pre-existing bug blocks it.**
With truncation fixed, a *new* symptom became visible (not caused by this fix - present
and re-checked in section 28's very first test transcript too, just previously masked by
the truncation and the already-fixed EAGAIN/busy-loop bugs): immediately after a field is
submitted - cleanly, completely, with no truncation - VMS shows `Password:`, then
*immediately*, with zero further input from the client, fails with `"User authorization
failure"` and re-prompts `Username:`. This happens whether the field just completed was
the username or the password, and happens within the same second as the write itself (no
20-second wait, no timeout - this is not the section 35/36 stall). A real login therefore
still cannot complete, for a different reason than before.

### Still open

- The immediate automatic `Password:`-then-failure-then-`Username:` cycle, independent of
  the truncation bug just fixed - not yet root-caused. Candidates worth checking first:
  whether the disposable padding bytes (harmless for echo and for the *current* field's
  submitted content) are nonetheless being counted somewhere as a phantom extra line for
  the *next* field; or a genuine `LOGINOUT`/`LGI_RETRY_LIM`-related dialog-state issue
  independent of anything this port's own code controls.
  `dropbear/vms/test/real_login_repro.py` would need extending to drive a real password
  and check for this specific symptom, the same way it already checks for `Password:`.
- Everything else already listed in sections 17-36's "Still open" that this section
  doesn't touch.

## 38. Phase 3: root-caused the Password-failure cycle as two separate bugs; a real
    login now succeeds; a final DCL-prompt stall is still open (2026-12-04)

Picked up directly from section 37's "still open" item: the immediate, automatic
`Password:` -> `"User authorization failure"` -> `Username:` cycle, with zero further
input and no timeout, even with byte-perfect credentials.

**Independent verification the account/credentials are entirely correct:** logged in via
`telnet 2023` (VMS's own `TELNET`/`TTDRIVER` path, not this port's `PTD$`/`vms_pty.c`
path at all) with the exact same `TESTSSH` credentials - succeeded cleanly, reached a
genuine `$` prompt, `LOGOUT` worked. This conclusively isolated the bug to the `PTD$` pty
path specifically, not the account, not the password, not `SYSUAF`.

**Two red herrings ruled out directly, not just suspected:**
- VMS's break-in evasion (`SHOW INTRUSION` `SUSPECT` records, `LGI_BRK_LIM`/`LGI_BRK_TMO`)
  - cleared the records and retried: identical failure. A fresh attempt sometimes created
  no new record at all. Not the cause.
- `TESTSSH` had `Pwdchange: (pre-expired)` (from `/FLAGS=PWD_EXPIRED` set at account
  creation, forcing an extra password-change dialog) - fixed via `AUTHORIZE`
  (`/PWDLIFETIME=0 /NOPWDEXPIRED /FLAGS=NOPWD_EXPIRED`). Login still failed identically
  afterward. Not the cause.

**Bug A (found and fixed): `LOGINOUT`'s password-field read doesn't wait for
asynchronously-delivered input - it has to already be sitting in the type-ahead buffer
*before* the read is issued, or it fails instantly.** Built `probes_pty/pty_probe6.c`, a
minimal, dropbear-free standalone probe (same shape as `pty_probe4.c`/`pty_probe5.c`)
driving a complete username -> password -> `$` -> `LOGOUT` sequence with its own
`PTD$CREATE`/`SYS$CREPRC`/async `PTD$READ`+`PTD$WRITE` state machine. **Reproduced the
exact same instant-failure cycle with zero dropbear code involved** - proving it's a
genuine VMS/`PTD$`/`LOGINOUT` interaction, not a bug in this port's channel/session code.
Tested sending the username and password *together, in one single `PTD$WRITE` call*,
immediately on seeing `Username:` - not waiting for `Password:` to become visible at all,
so the password is already sitting in the type-ahead buffer by the time `LOGINOUT`
actually issues its password-field read. **This worked**: the real welcome banner and
`"N failures since last successful login"` message appeared - the unambiguous signature
of a *successful* login (matching what the telnet test showed), with no
`"User authorization failure"` anywhere.

This isn't a fix this port can ship as-is (a real SSH client can't predict the password
before the server has even shown `Password:` - it arrives in its own, later network
packet, same as a human typing it after seeing the prompt), but it conclusively narrows
the actual defect: `LOGINOUT`'s password-field read resolves against whatever's
*already* buffered rather than genuinely blocking/waiting for async-delivered `PTD$WRITE`
input, so data that arrives even slightly after the read is issued is treated as "nothing
typed" and the field fails instantly. (The real bytes aren't lost - a later `Username:`
prompt's echo showed the real password text sitting unconsumed in the type-ahead
buffer.) **Still unresolved**: whether there's a legitimate fix for the *normal* case
(password arriving after the prompt, as any real client does) short of this contrived
pre-staging trick. Parking this for now since Bug B (below) turned out to be the one
actually blocking a real connection's login in practice.

**Bug B (found and fixed): `PTD$CREATE`'s `charbuff`/`bufflen` arguments - always passed
as `0, 0` by this port until now - are the pty's terminal characteristics at creation
time, not optional.** Passing `0, 0` creates a pty with `class`/`type`/`width`/`page` all
zero, not a valid terminal class at all. Found by getting xterm's VMS port (`vms.c`,
Debian source) fetched for reference: it builds an explicit 12-byte characteristics block
(`class`, `type`, `page_width`, 3 characteristics bytes, `length`, 4-byte extended word),
populated from a real device's own `DVI$_DEVTYPE`/`DVI$_DEVCLASS`/`DVI$_DEVDEPEND`/
`DVI$_DEVDEPEND2`, before ever calling `ptd$create`. This port built the same block from
`TT:` (this session's own real controlling terminal, via `SYS$ASSIGN`+`SYS$GETDVIW` -
name-based `SYS$GETDVIW` with no channel returned `SS$_BADPARAM` for both `FTA0:` and
`TT:`; it only worked channel-based, and only with full 4-byte buffers for
`DVI$_DEVTYPE`/`DVI$_DEVCLASS`/`DVI$_DEVDEPEND` - 1/3-byte truncated buffers, which is
what the struct's own field sizes implied, also returned `SS$_BADPARAM`). Verified the
struct's raw bytes field-by-field against what was actually passed to `PTD$CREATE` (no
padding/alignment mismatch - `sizeof` was exactly the expected 12).

Passing real, non-zero characteristics changed behavior immediately and visibly (proof
`PTD$CREATE` really does apply this buffer, it's not ignored): with all-zero
characteristics, every prompt/banner echoed in forced uppercase only (`TT$M_LOWER` off);
with real characteristics copied from `TT:`, lowercase worked normally. This is now
applied: `vms_pty.c`'s `vms_pty_start()` builds the same characteristics block from the
session's own terminal before calling `PTD$CREATE`, instead of passing `0, 0`.

A direct `$QIO IO$_SENSEMODE` on a `PTD$CREATE`-returned channel was tried as a cheaper
alternative to the `TT:`/`DVI$_DEVDEPEND*` dance above, and returned `SS$_BADPARAM` -
**`PTD$` channels don't answer generic `$QIO` at all**, only `PTD$READ`/`PTD$WRITE`/
`PTD$DELETE`/`PTD$SET_EVENT_NOTIFICATION`/`PTD$CANCEL`/`PTD$DELETE` and `SYS$GETDVIW` -
confirming the characteristics block has to be supplied at `PTD$CREATE` time, there's no
way to patch it in afterward.

### Still open

- **A final stall**: even with Bug B's characteristics fix and a `LOGIN.COM` present for
  `TESTSSH` (added one to rule out a missing-file issue - ruled out, it runs fine, its own
  `WRITE SYS$OUTPUT` output arrives cleanly), `LOGINOUT` authenticates, runs `SYLOGIN.COM`
  and `LOGIN.COM` successfully (confirmed: `SYLOGIN.COM` disabled entirely at one point as
  a direct test - identical stall either way, so it's not the cause), starts `DCL` as its
  second image (confirmed via `ACCOUNTING/FULL` - `Images executed: 2`), and then **never
  prints its `$` prompt**, for the full length of whatever timeout is given it (tested up
  to 60s). `SHOW SYSTEM`/`SHOW PROCESS` from a second, concurrent session (needed raising
  `TESTSSH`'s `MAXJOBS` via `AUTHORIZE` - was 1, now 3 - to get a second concurrent session
  at all) show the process alive and in `LEF` (local event flag wait) the whole time, not
  looping/spinning (not the section 24-27 kernel busy-loop class of bug) - consistent with
  either a normal "waiting for input" `LEF` (if `$` was actually written but never
  delivered to this port's own `PTD$READ` for some reason) or a genuine wait on something
  that never arrives. `ACCOUNTING/FULL`'s `Final status text: %RMS-F-RER, file read
  error` is very likely just the downstream consequence of this port's own 60-second
  giving-up `PTD$DELETE` yanking the device out from under whatever `DCL` was blocked on,
  not the original cause.
  - Explicitly ruled out as the cause: `SYLOGIN.COM` (disabled entirely, no change);
    missing `LOGIN.COM` (added one, no change); the characteristics block (tried
    all-zero, `TT:`'s real values, and `FTA0:`'s real values - byte-verified correct in
    all three cases - identical stall every time); explicit `SYS$CREPRC` `error` channel
    (was `0`/unspecified, tried explicit `&io_dsc` - no change); `PTD$SET_EVENT_NOTIFICATION`
    registration for `PTD$C_SEND_XON`/`SEND_XOFF`/`SEND_BELL`/`CHAR_CHANGED` (xterm's `vms.c`
    registers these before spawning `LOGINOUT` - added the same four registrations here,
    all returned `SS$_NORMAL`, no change in the stall). None of these moved the symptom at
    all, which is itself useful signal: whatever this is, it's not sensitive to any of
    them.
  - The first pass at the `PTD$C_*` event-notification codes above used a *guessed*
    numbering (sequential, 1-based, in the order the I/O User's Reference Manual's
    Table D-2 lists them) - the manual gives no numbers, only symbol names. That guess
    was **wrong**: the real `$PTDDEF` values turned up in `dropbear/vms/test/PTDDEF.H`
    (already in this project - not from a web mirror, those were all unreachable), and
    they're 0-based with `SEND_BELL`/`SEND_XOFF` swapped relative to the manual's table
    order (`SEND_XON=0, SEND_BELL=1, SEND_XOFF=2, STOP_OUTPUT=3, RESUME_OUTPUT=4,
    CHAR_CHANGED=5, ABORT_OUTPUT=6, ...`). The guessed values (`XON=1, XOFF=3, BELL=2,
    CHAR_CHANGED=6`) had silently registered for the *wrong* events throughout (the
    guessed "`CHAR_CHANGED`" was actually real `PTD$C_ABORT_OUTPUT`) - confirming
    `SS$_NORMAL` doesn't validate the `type` argument meaningfully, exactly the risk
    flagged the first time. **Redid it with the correct values in `pty_probe6.c` and
    reran**: identical stall. So this is now a properly confirmed rule-out, not a
    guess-based one.
  - **Confirmed directly, via `SDA` (`ANALYZE/SYSTEM`) attached to the live hung
    process**: `DCL` genuinely has issued its own interactive terminal read, and it's
    sitting there waiting, not spinning or stuck in any kernel busy-loop (not the
    section 24-27 class of bug). `SHOW PROCESS/ID=<pid>/CHANNELS` showed channel `0040`
    to the pty device marked `Busy`; `SHOW DEVICE <device>/FULL` showed exactly one
    queued IRP on that device, a genuine pending I/O request (not an artifact of the
    probe's own cleanup - this was captured *while the process was still alive*, by
    `SPAWN/NOWAIT`-ing the probe to free the console for a concurrent `ANALYZE/SYSTEM`
    session, rather than needing a second login).
  - **Tried PTD$'s "read event notification" mechanism** (`PTD$C_START_READ`/
    `MIDDLE_READ`/`END_READ`, enabled via `PTD$C_ENABLE_READ`) on the theory that a
    terminal read's embedded prompt string is relayed through this separate mechanism,
    not through ordinary `PTD$WRITE` data - which would explain why the `$` prompt's
    bytes never arrive via this port's regular `PTD$READ` even though everything earlier
    in the same session (banner, `LOGIN.COM` output) does. **Partially confirmed,
    partially not**: the notifications genuinely fire, and line up exactly where
    expected - `START_READ`/`MIDDLE_READ` fire for `Username:`, `Password:`, and then a
    third time right where the `$` prompt should be (`END_READ` also fires correctly for
    the first two, confirming the mechanism works) - but for that third, final read,
    `MIDDLE_READ` fires (meaning VMS itself considers the prompt string "finished
    sending") and then `END_READ` never fires (the read stays genuinely outstanding -
    tested up to 150s, not just slow) and the prompt's actual text still never surfaces
    through `PTD$READ`. So VMS's own internal bookkeeping believes it sent something,
    but this port's master-side channel never receives it.
  - **Ruled out flow control as the cause too**: registered printing AST handlers (not
    no-ops) for `PTD$C_SEND_XON`/`SEND_XOFF`/`STOP_OUTPUT`/`RESUME_OUTPUT`/
    `ABORT_OUTPUT` - none of them fire at any point, so this isn't a stuck XON/XOFF or
    an aborted/stopped-output condition either.
  - **Compared directly against DEC's own `SYS$EXAMPLES:LOGGER.C`** (already used as
    reference in earlier sections) for how a known-working implementation handles its
    *read* side specifically (as opposed to the *write*-side echo-buffer usage already
    covered in sections 31/32): its real event registration is only `SEND_BELL`/
    `SEND_XOFF`/`SEND_XON`/`CHAR_CHANGED` - it does **not** use `PTD$C_ENABLE_READ`/
    `START_READ`/`MIDDLE_READ`/`END_READ` at all, and its own read loop is a plain
    `PTD$READ`+re-queue-on-completion, structurally identical to this port's. That's
    useful negative evidence: the read-event mechanism isn't what a normal, working pty
    master actually needs for this, so it's very unlikely to be the fix here either,
    even though it's real and does something observable.
  - Not yet tried: checking whether a real telnet/FTP session's own pty is set up via
    some additional mechanism beyond `PTD$CREATE`+`SYS$CREPRC` that this port doesn't
    replicate (xterm's `vms.c` also creates a mailbox via `sys$crembx`, though that one is
    documented as being for subprocess-death notification via `SYS$CREPRC`'s `mbxunt`
    argument, not pty I/O itself, so it's a weak lead); whether supplying `PTD$WRITE`'s
    own `echobuf`/`echobuf_len` arguments (always `0, 0` in this port, per the
    already-made decision in sections 31/32 to rely on whatever `PTD$READ` happens to be
    pending instead) matters specifically for *this* symptom, even though that decision
    was reasonable for the write-side echo case it was made for.
  - Reproducible, no human typing needed, via `pty_probe6.c` (now checked into
    `probes_pty/`) with `TESTSSH`'s password on `argv[1]`.
- Bug A's proper fix (the *normal*, password-arrives-after-the-prompt case) is still
  unresolved - parked since Bug B turned out to be what's actually blocking a real
  connection today.
- Everything else already listed in sections 17-37's "Still open" that this section
  doesn't touch.

## 39. Phase 3: corrected a wrong $QIO assumption; compared live against a working
    telnet session via SDA; exhausted the characteristics theory entirely (2026-12-09)

Resumed directly from section 38's "Still open" list. Two concrete new results, one of
them a correction to something section 38 itself got wrong.

**Correction: `$QIO` genuinely does work on PTD$ channels.** Section 38 concluded
otherwise from a direct `IO$_SENSEMODE` test that returned `SS$_BADPARAM`. That test used
`26` for `IO$_SENSEMODE` - which is wrong. Fetched a real VMS GCC `iodef.h` mirror (the
same reliable source that gave correct `$PTDDEF`/`$DVIDEF` values earlier): the real
values are `IO$_SETCHAR=0x1A` (26 - the value section 38 was actually calling by
accident), `IO$_SENSEMODE=0x27` (39), `IO$_SETMODE=0x23` (35). Retested with the correct
function code: `SYS$QIOW` with real `IO$_SENSEMODE` on a `PTD$CREATE`-returned channel
**succeeds** (`SS$_NORMAL`, a real characteristics buffer comes back). `IO$_SETMODE`
with the real function code also succeeds (see below). So the characteristics buffer can
be patched after creation too, not just supplied at `PTD$CREATE` time as section 38
assumed - this just didn't end up being the fix (next finding).

**Live comparison against a WORKING telnet session via SDA.** Logged in via
`telnet 2023` as `TESTSSH`, held the connection open right at a successful `$` prompt
(`time.sleep()` in the test script, not closing the connection), and used
`SPAWN/NOWAIT` on the console plus a concurrent `ANALYZE/SYSTEM` to inspect it live -
same technique as section 38, just pointed at a *working* session this time instead of
the hung one. Compared directly against the broken `pty_probe6.c` case:

- `SHOW PROCESS/ID=<pid>/CHANNELS`: structurally identical in both cases (channel to the
  terminal device marked `Busy`, `DCL.EXE`/`DCLTABLES.EXE` loaded as section files).
- `SHOW DEVICE <device>/FULL`'s I/O request queue: the pending IRP's `FUNC`, `CHAN`, and
  `STATUS` fields are **byte-for-byte identical** between the working and broken case
  (`FUNC=C000`, `CHAN=FFC0`, `STATUS=0203`, same `"nop bufio,func,termio"` decode). This
  conclusively rules out "`DCL` issues a different kind of read in the broken case" -
  it's requesting the exact same thing either way.
- `SHOW DEVICE <device>/FULL`'s top-level `Characteristics:` *did* differ, in two ways:
  - The `DEVDEPEND`/`DEVDEPND2` words (terminal characteristics, TT_CHAR/TT2_CHAR):
    working `180012A0`/`00001004` vs broken `180012B0`/`00001000` - a real difference in
    bits that do exist within the terminal characteristics buffer's scope.
  - The second `Characteristics:` line (a *device*-level characteristics word, not a
    terminal one): working showed `rtt,noclu`, broken showed `nnm,noclu`. Looked up the
    real `DEV$M_*` values (same `iodef.h`/`devdef.h` mirror): `DEV$M_RTT=0x4` ("Remote
    TerminaL", matching a network-originated pty) is set on the working telnet pty and
    clear on ours; `DEV$M_NNM=0x200` is set on ours instead. This bit lives in the UCB's
    own device-characteristics word, not in `PTD$CREATE`'s 12-byte terminal
    characteristics buffer at all.

**Tested both differences directly, and neither is the fix:**
- Forced the terminal characteristics to the working session's *exact* live values
  (`0x00500042`/`0x180012A0` - matching `class`/`type`/`page_width` unchanged, but the
  base characteristics byte that reads back as `0xB0` on this port's own pty, not the
  `0xA0` it was created with, and the TT2 extended word `0x1004` not `0x1002`) via a
  fresh `IO$_SETMODE` call issued right as the "Last interactive login" banner line
  arrives (right before `DCL` would issue its own prompt). The `$QIO` itself succeeds -
  but the stall is identical afterward: `START_READ`/`MIDDLE_READ` fire for the same
  phantom third read, `END_READ` never fires, no prompt text ever arrives. This, plus
  three *other* characteristics variants tried across sections 38-39 (all-zero, `TT:`'s
  values, `FTA0:`'s values) with the SAME outcome every time, rules out terminal
  characteristics entirely, in every form tried - it's very unlikely to be any TT_CHAR/
  TT2_CHAR bit combination at all.
  - Interesting side-note, not yet explained: this port's own pty's base characteristics
    byte reads back as `0xB0` via a live `SENSEMODE` once login is under way, even though
    it was created with `0xA0` (matching what both `TT:` and `FTA0:` report) - something
    changes one bit mid-session (most likely `LOGINOUT`'s own `NOECHO` toggling for the
    password prompt, though that's a guess, not confirmed). Not investigated further
    since forcing the "right" value back didn't change the outcome anyway.
- Tried setting `DEV$M_RTT` directly via `IO$_SETCHAR` (now that `$QIO` is confirmed to
  work on these channels) - tried four different plausible buffer layouts (clear/set
  longword pairs in both orders, a single replacement longword, a 3-longword layout).
  **All four returned `SS$_BADPARAM`** - `IO$_SETCHAR` doesn't seem to work on a
  `PTD$CREATE`-returned channel at all (unlike `SENSEMODE`/`SETMODE`, which do), at least
  not with any of the layouts tried. Given this bit lives at the UCB/device level rather
  than the terminal-characteristics level, it's plausible it's simply not settable from
  an unprivileged `PTD$CREATE` caller at all, and is instead set automatically by
  whatever privileged mechanism `TCPIP$INETACP` uses internally to create *its* ptys -
  not something this port's public, unprivileged `PTD$CREATE`/`SYS$CREPRC` usage can
  replicate. Not confirmed either way; just not fixable this way if true.

### Still open

- The underlying stall is unchanged from section 38: `DCL` issues what looks like a
  completely normal, correctly-formed interactive read (now proven identical, not just
  similar, to a working session's own read), but the prompt text never arrives via
  `PTD$READ` and the read never completes. Characteristics (terminal AND device-level,
  every variant tried) are now very thoroughly ruled out as the cause.
- Genuinely unexplored at this point: whatever privileged/internal mechanism
  `TCPIP$INETACP` uses to create its own ptys that isn't exposed via the public
  `PTD$CREATE` interface this port (and xterm's `vms.c`, and `LOGGER.C`) all use. If
  `DEV$M_RTT` really does matter and really can't be set from unprivileged code, that
  would mean a complete, fully-interactive `DCL` session over a *user-mode-created*
  PTD$ pty may not be achievable at all on this VMS version - as opposed to a limitation
  in this port's own code. Not confirmed; this is this investigation's current leading
  open question, not a conclusion.
- Everything else already listed in section 38's "Still open" that this section doesn't
  touch.

## 40. Phase 3: BREAKTHROUGH - root-caused the stall to `PRC$M_INTER`, using DEC's own
    `LOGGER.EXE` as a real-world control (2026-12-09)

The user asked directly: build and run DEC's own example code (or other public source
using this VMS version) to tell whether this is unique to this port, or a property of
this VMS/SIMH platform. This settled it decisively - and led straight to the actual root
cause.

**Ran DEC's own pre-built `SYS$COMMON:[SYSHLP.EXAMPLES]LOGGER.EXE` directly** (no
build needed - it ships compiled). `LOGGER.C`'s own design turned out to use
`LIB$SPAWN` (not `SYS$CREPRC` directly) to create a **non-detached subprocess** running
plain `DCL` - no `LOGINOUT`, no fresh authentication, since a `SPAWN`ed subprocess
inherits the parent's login. Running it interactively: `SHOW TIME`, `SHOW SYSTEM`, and
`LOGOUT` all worked completely normally - prompts, output, and the `$` prompt itself all
flowed through the bare PTD$ pty perfectly. **This proves PTD$ pseudo-terminals on this
VMS/SIMH platform can host a fully interactive DCL session - the platform itself is
not the problem.**

That narrowed the question to: what's different between `LIB$SPAWN`'s approach and this
port's `SYS$CREPRC(PRC$M_DETACH | PRC$M_INTER, LOGINOUT.EXE)`? Tested each variable in
isolation using `pty_probe6.c`:

1. **Dropped `PRC$M_DETACH` (kept `PRC$M_INTER`, kept `LOGINOUT.EXE`)**: made things
   *worse* - failed immediately, at the very first (`Username:`) read, not just the
   final `$` one. Confirms `PRC$M_DETACH` is genuinely required for `LOGINOUT` to work
   at all (expected - interactive logins are normally detached processes) and isn't the
   cause.
2. **Tried running `SYS$SYSTEM:DCL.EXE` directly as the image, but kept
   `PRC$M_INTER`**: still showed the full `Username:`/`Password:` dialog regardless of
   `image_str` - confirms `PRC$M_INTER` forces `LOGINOUT.EXE` to run first no matter what
   image is actually requested. (This invalidated the test as originally designed, but
   is itself a useful, confirmed fact about `PRC$M_INTER`'s behavior.)
3. **Dropped `PRC$M_INTER` (kept `PRC$M_DETACH`), with `DCL.EXE` as the image**: **a
   complete, clean login and logout.** `DCL` printed `SYLOGIN.COM`'s own echoed output
   (`$ Set NoOn`, `$ VERIFY = ...` - `VERIFY` is on for this login mode, something a
   normal interactive login doesn't show), then its own genuine, short, trailing `$ `
   prompt - the *exact* kind of 5-byte chunk that stalled forever in every single
   `PRC$M_INTER`-flagged test across sections 37-39. This time, responding to it with
   `LOGOUT` worked immediately: `END_READ` fired, `"LOGOUT"` echoed back, `"SYSTEM job
   terminated..."`, and full accounting information (buffered/direct I/O counts, page
   faults, CPU/elapsed time) printed cleanly. **The first complete login+logout of this
   entire investigation.**
   - (An earlier attempt at this same test produced a false "success" - the naive
     `stristr(data, "$")` prompt-detection matched on `SYLOGIN.COM`'s own echoed `"$ Set
     NoOn"` line and sent `LOGOUT` prematurely, mid-`SYLOGIN`. Fixed by requiring a
     short, trailing `"...$ "` specifically, not merely a chunk containing a dollar
     sign, before recognizing it as a real idle prompt.)
4. **Dropped `PRC$M_INTER`, with `LOGINOUT.EXE` as the image** (to see if real
   authentication could be preserved this way): **`LOGINOUT` no longer prompts for
   `Username:`/`Password:` at all** - it falls straight through to `DCL`/`SYLOGIN.COM`
   with no authentication dialog, and that `$` prompt arrives fine (consistent with
   #3). So `PRC$M_INTER` is also what makes `LOGINOUT` show the interactive
   authentication dialog in the first place - it isn't *only* the thing that breaks `$`
   delivery, it's also required for the actual login check this port needs.
5. **Tried `PRC$M_NETWRK` (0x80, found in `GNU_CC:[000000.INCLUDE.VMS]PRCDEF.H` -
   the flag network-originated logins like `TELNET`/`FTP` plausibly use) in place of
   `PRC$M_INTER`**: produced no output at all, not even the welcome banner - this flag
   evidently needs additional setup (a network connection info block, specific logical
   names, or similar) that a bare `SYS$CREPRC` call doesn't provide. Not pursued further
   without understanding what that setup is.

**Conclusion: `PRC$M_INTER` is the confirmed root cause of the entire investigation's
stall (sections 35-39's unresolved symptom) - and it's also the only flag found so far
that makes `LOGINOUT` show the `Username:`/`Password:` dialog this port needs.** These
two facts are in direct tension: this port cannot currently get a real, interactive
credential check *and* a working post-login `$` prompt from the same `SYS$CREPRC` call.
Telnet/FTP sessions get both (confirmed throughout this investigation they work fully),
so whatever `TCPIP$INETACP` does internally to create *its* login processes must thread
this needle somehow - likely via a privileged mechanism, a different flag this port
hasn't found/tried yet, or additional setup (a connection info block, specific device
characteristics established *before* process creation, or similar) this port's minimal,
unprivileged `SYS$CREPRC` call doesn't replicate.

### Still open - and a real design decision ahead

- The literal next technical question: is there a `SYS$CREPRC` flag/setup combination
  that gets a real interactive login dialog *and* a working `$` afterward? Not yet
  found. `PRC$M_NETWRK` alone didn't work as a drop-in replacement for `PRC$M_INTER`
  (produced no output at all) but wasn't investigated deeply - it may need additional,
  undiscovered setup to function at all.
- **A real architectural option, not yet discussed with the user**: since a `$`-prompt-
  producing login *is* achievable without `PRC$M_INTER` (section 40 point 3, proven), one
  path forward is to stop relying on `LOGINOUT.EXE`'s own interactive dialog entirely -
  validate the SSH-supplied username/password this port's own code (via whatever
  documented, callable VMS authentication mechanism exists for this - needs research,
  not yet identified), then spawn `DCL.EXE` (or `LOGINOUT.EXE` without `PRC$M_INTER`)
  directly for the now-independently-authenticated user. This is a genuine change to how
  this port authenticates users, not a small fix - deliberately not implemented without
  discussing it with the user first.
- Everything else already listed in section 39's "Still open" that this section doesn't
  touch (the `DEV$M_RTT`/characteristics findings may or may not still be relevant once
  the `PRC$M_INTER` question is resolved - not re-tested in combination with this
  section's findings yet).

## 41. Phase 3: researched the real design question from section 40 - a working, but
    not yet complete, path identified (2026-12-09)

User asked to research the options for section 40's open design question (authenticate
independently of `LOGINOUT`'s own dialog) before building anything. Findings:

**`$ACM`/`$ACMW` (VMS's modern, documented "Authentication and Credential Management"
service, which `LOGINOUT` itself uses internally on current VSI-maintained OpenVMS) does
not exist on VAX.** Confirmed empirically, not just from reading docs whose headers only
mention Alpha/Itanium/x86-64: a minimal C program calling `SYS$ACM` failed to link on
this exact system with `%LINK-W-NUDFSYMS, 1 undefined symbol: SYS$ACM`. This path is a
dead end for this project - ACME was never backported to VAX.

**The older, VAX-era equivalent - `SYS$GETUAI` + `SYS$HASH_PASSWORD` +
`SYS$SCAN_INTRUSION` - does exist and links cleanly on this VAX**, confirmed the same
way (a 4-function link test succeeded with zero undefined symbols). This is a
real, documented, VAX-compatible technique (an HPE "Ask the Wizard" answer confirms
this is exactly how to "emulate the process LOGINOUT uses for authenticating a user");
found a complete, attributed worked example (comp.os.vms, Carl J. Lydick, 1996, via the
OpenVMS Programming FAQ section 3.8) and the official VMS 7.2-era System Services
Reference Manual pages for both services, confirming the exact calling sequence:

- `SYS$GETUAI(efn, &context, &username_desc, itemlist, iosb, astadr, astprm)` - item
  list is the same 4-field layout (buflen word, item code word, buffer address
  longword, return-length address longword) already used elsewhere in this port
  (`struct getdvi_item`). Relevant item codes: `UAI$_SALT` (word), `UAI$_ENCRYPT` (byte,
  the hash algorithm - `UAI$C_PURDY_S` is current since VMS 5.4), `UAI$_PWD` (quadword,
  the stored hash). **Requires `BYPASS` or `SYSPRV` to look up any account other than
  the caller's own** - not a new requirement for this port, which already needs
  privilege for other things (pty/process creation).
- `SYS$HASH_PASSWORD(&password_desc, alg, salt, &username_desc, &hash)` - hashes the
  plaintext password the same way the stored one was hashed (the username is folded
  into the hash itself for `PURDY_S`, so it must match exactly). Compare the 8-byte
  result against `UAI$_PWD`'s value for a match.
- `SYS$SCAN_INTRUSION` - not yet looked into further this session (de-prioritized once
  the bigger surprise below turned up) - needed to properly record/check break-in
  evasion the way `LOGINOUT` does, so a failed SSH login attempt still counts toward
  `LGI_BRK_LIM` etc.

**While testing this path's natural next step, found something unexpected: xterm's
`vms.c` flag combination (`PRC$M_INTER | PRC$M_NOPASSWORD | PRC$M_DETACH`, present in
its source since section 38 but never actually tried) produces a complete,
immediate login+logout with `LOGINOUT.EXE`, keeping `PRC$M_INTER`.** No `Username:`/
`Password:` prompt appears at all - `LOGINOUT` skips straight to `DCL`'s `$` prompt,
which arrives and works perfectly (tested: `SHOW USERS`, `LOGOUT`, full `"...logged
out at..."` confirmation, no stall). This looked like it might sidestep the whole
`SYS$GETUAI`/`$HASH_PASSWORD` plan entirely - supply the already-validated UIC to
`SYS$CREPRC` and let `LOGINOUT` do the rest.

**It doesn't, quite: `PRC$M_NOPASSWORD` ignores `SYS$CREPRC`'s own `uic` argument
entirely.** Tested explicitly: passed `TESTSSH`'s real UIC (`0x00C00001`, from
`[000300,000001]`) as the `uic` argument - `SHOW USERS` and the final `"...logged out
at..."` message both still showed `SYSTEM` (the *creating* process's own identity), not
`TESTSSH`. This matches the documented behavior of detached-process username
inheritance (confirmed earlier via an HPE forum thread: a detached process's username
comes from its creator's `JIB$T_USERNAME`, overridable only by a sufficiently
privileged process actively changing it) - `PRC$M_NOPASSWORD` isn't "trust this UIC I
give you," it's "don't bother checking anything, just inherit the creator's identity."
Not useful on its own for impersonating an arbitrary SSH-authenticated user.

### Recommendation - a real design decision for the user

Putting both findings together, the actually-complete, correct architecture looks like
this (nothing below is implemented yet):

1. On receiving SSH credentials, validate them this port's own way:
   `SYS$GETUAI` (salt, algorithm, stored hash, and - needed for the next step -
   the account's UIC, authorized privileges, quotas, default device/directory,
   `LGICMD`) + `SYS$HASH_PASSWORD` + a hash comparison, plus `SYS$SCAN_INTRUSION` for
   break-in evasion bookkeeping.
2. **Run `DCL.EXE` directly** (not `LOGINOUT.EXE` at all - section 40 already proved
   this works cleanly over `PTD$`, no flag combination tried with `LOGINOUT.EXE`
   itself gets a working `$` *and* keeps real per-account identity), via `SYS$CREPRC`
   with the account's *real* UIC, privilege mask, and quota list - supplied directly
   from the `$GETUAI` results, not inherited from the creator and not looked up by
   `LOGINOUT` internally.
3. Replicate what `LOGINOUT` would otherwise have done: define `SYS$LOGIN`/
   `SYS$LOGIN_DEVICE`/`SYS$SCRATCH`, run the account's `LOGIN.COM` if present, check
   account expiration/`DISUSER`/time-of-day restrictions before step 2 (since skipping
   `LOGINOUT` means nothing else checks these), and update last-login time via
   `SYS$SETUAI` on success.

This is a genuine, non-trivial reimplementation of a meaningful slice of `LOGINOUT`'s
own logic - a real architectural change to how this port authenticates users, not a
small fix. It is well-trodden ground (this is, in essence, what `LOGINOUT.EXE` and
`TCPIP$INETACP`'s own internal login path both do, just assembled from public,
documented building blocks instead of DEC-internal ones) and every individual piece
has now been confirmed to exist and link on this exact VAX - but it has not been
attempted yet, deliberately, pending the user's go-ahead given the scope.

### Still open

- `SYS$SCAN_INTRUSION`'s exact calling sequence - not yet researched in detail.
- The exact `$GETUAI` item codes needed for privilege mask and quota list construction
  (have UIC/salt/algorithm/hash confirmed; privilege/quota items not yet looked up).
- Whether `LOGIN.COM` execution, restriction checking, and `SYS$SETUAI` bookkeeping are
  better done by this port's own code before `SYS$CREPRC`, or by chaining through a
  small intermediate detached image that does the setup then activates `DCL.EXE` -
  not decided.
- Everything else already listed in section 40's "Still open" that this section
  doesn't touch.

## 42. Phase 3: implemented the section 41 architecture - a genuine, severe
    integration bug found and fixed along the way; the credential check itself
    still rejects a known-correct password (2026-12-09)

User said "do it" to section 41's proposed architecture, after an explicit check-in
confirming they're fine with this port's own code now handling the plaintext VMS
password in memory (a real reversal of `vms_pty.h`'s original "never touched by this
code" design - flagged and confirmed before writing anything).

**What got built, in `vms/vms_pty.c`:**
- `vms_pty_start()` no longer spawns anything. It writes a synthetic `"Username: "`
  prompt into a new `synth_out` ring buffer and returns immediately - `logged_in` is 0
  from here until authentication succeeds.
- `vms_pty_read()`/`vms_pty_write()` are now dispatchers: while `!logged_in`, reads
  drain `synth_out` instead of the real `PTD$READ` ring, and writes go through
  `vms_login_process_byte()` - a small line-editor (backspace, 32-char limit, CR/LF
  terminates a line) that echoes the username line (appending to `synth_out`) but not
  the password line (no real NOECHO needed - the SSH client isn't echoing locally
  either, since this port requested a server-side pty).
- On a complete password line, `vms_authenticate()` runs: `SYS$GETUAI` (two calls - the
  `struct getdvi_item` item-list array this port already used for `SYS$GETDVIW` only
  had room for a handful of entries) for `UAI$_SALT`/`UAI$_ENCRYPT`/`UAI$_PWD`/
  `UAI$_UIC`/`UAI$_PRIV`/`UAI$_FLAGS` (checking `UAI$M_DISACNT`) plus every quota this
  port could find an item code for, then `SYS$HASH_PASSWORD` on the typed password,
  compared against the stored `UAI$_PWD` hash. All item code values came from this
  VAX's own `GNU_CC:[000000.INCLUDE.VMS]UAIDEF.H`/`PQLDEF.H`, not a web mirror.
- On success, `vms_pty_spawn_dcl()` runs `SYS$SYSTEM:DCL.EXE` directly via `SYS$CREPRC`
  with the real UIC/privilege-mask/quota-list/base-priority from the lookup above, and
  `PRC$M_DETACH` alone (no `PRC$M_INTER` - section 40's confirmed fix). The quota list
  is built as raw bytes (byte code + longword value pairs, `PQL$_LISTEND`-terminated),
  not a struct, to avoid relying on this compiler's packing behaviour for an
  intentionally-unaligned layout.
- On failure, up to `VMS_LOGIN_MAX_ATTEMPTS` (3) retries, then disconnect - matching the
  spirit (not yet the mechanism - `SYS$SCAN_INTRUSION` isn't wired up) of VMS's own
  `LGI_BRK_LIM`.

**A real, severe bug found and fixed getting this far at all: a stale "is the session
already over" check closed the write side before the first keystroke could arrive.**
First attempt end-to-end (fresh `TESTSSH` key pair + `AUTHORIZED_KEYS.`, real `ssh -tt`
via `pexpect`) showed `"Username: "` arriving correctly, but the typed reply never
produced a `"Password: "` prompt - timed out every time, no matter what. Added
temporary `dropbear_log`+`fflush(stderr)` diagnostics at the actual data-arrival point
(`common_recv_msg_channel_data()` in `src/common-channel.c`) and found, after two
different staging mistakes of this investigation's own (see below), that it was being
called with `fd=-1` for the client's very first keystroke - the data was being silently
dropped by `common-channel.c` itself, before ever reaching this port's new code.

Root cause: `svr-chansession.c`'s `sesscheckclose()` returns `chansess->pid == 0` as "the
session has already exited" (a VMS-specific convention, documented in its own comment,
standing in for the SIGCHLD this platform doesn't have). `chansess->pid` comes from
`vms_pty_pid()`, which returns `pty->pid` - and `pty->pid` is only ever set by
`SYS$CREPRC`, which `vms_pty_start()` no longer calls. So for the entire pre-login
dialog, `pty->pid` stayed at its zeroed-on-create value of 0, `sesscheckclose()` reported
"already closed" on the very first check, and `common-channel.c`'s `checkclose()`
immediately `SHUT_WR`'d `channel->writefd` - right after the prompt went out, before the
user could ever type a reply. **Fixed** by setting `pty->pid = 1` (a dummy nonzero
sentinel) in `vms_pty_start()`, overwritten with the real `SYS$CREPRC` pid once
`vms_pty_spawn_dcl()` actually runs. Confirmed fixed: the full `Username:` -> `Password:`
dialog now completes over a real SSH connection.

**Two of this session's own process mistakes, worth recording so they're not repeated:**
- Rebuilding via `BUILD_SERVER ONE <file>` needs the *absolute* VMS path
  (`DUA1:[DB.SRC]COMMON-CHANNEL.C`), not a bare filename - `compile_one`'s
  `f$parse(f,,,"DEVICE")`/`"DIRECTORY"` resolves relative to whatever the *current*
  default directory happens to be, which silently compiles (or fails to find) the wrong
  copy otherwise.
- `vms/stage.sh` only stages the crypto/Phase 2 pieces - editing anything under `src/`
  (like `common-channel.c`) also needs `vms/stage_server.sh` run before `upload.sh`, or
  the upload silently re-sends the *old* copy with no error at all. Lost real time to
  this twice in a row before checking the uploaded file's content directly
  (`SEARCH DUA1:[DB.SRC]COMMON-CHANNEL.C <marker-string>`) to confirm it actually arrived.

**Found and fixed the password-rejection bug too: both the username and the password
need upcasing before hashing, not just the username.** Added targeted `dropbear_log`
diagnostics inside `vms_authenticate()` itself (one line after each `SYS$GETUAI` call,
one before the `DISACNT` check, one after `SYS$HASH_PASSWORD`) and found both `GETUAI`
calls succeeding, `DISACNT` clear, and `SYS$HASH_PASSWORD` itself returning success -
but with a computed hash that simply didn't match the stored one. VMS passwords are
case-insensitive by default (upcased before hashing/storing, unless an account has
mixed-case passwords specifically enabled) - `TESTSSH`'s real password has lowercase
characters, and this port's code was hashing it exactly as typed, not as
`AUTHORIZE`/`LOGINOUT` would have upcased it when the stored hash was originally
computed. **Fixed** by uppercasing the password (alongside the username, already
upcased defensively per the FAQ's own worked example) immediately before the
`SYS$HASH_PASSWORD` call. Confirmed with the same diagnostics: computed and stored
hashes now match, and - for the first time in this entire project - **a complete,
successful SSH login and logout, with real `SYSUAF` password validation, over a real
SSH connection**: `Username:`/`Password:` dialog, `SYLOGIN.COM`'s own echoed setup,
a genuine `$` prompt, `SHOW USERS`, `LOGOUT`, and full accounting output, all correct.

All temporary diagnostics (in both `vms/vms_pty.c` and `src/common-channel.c`) have
been removed; rebuilt clean and reconfirmed the same successful login+logout against
the cleaned-up production code, not just the diagnostic build.

**One real, non-cosmetic-but-not-security-relevant gap found along the way:**
`SHOW USERS` reports the new session as `SYSTEM`, not `TESTSSH`. The *security-relevant*
identity (UIC, privileges, quotas - all passed directly to `SYS$CREPRC` from the
`SYS$GETUAI` lookup) is correctly `TESTSSH`'s own, so access control is right; what's
wrong is purely the display name (`JIB$T_USERNAME`), which this port never sets and
which defaults to being inherited from the *creating* process (the dropbear server
itself) since `LOGINOUT` - which would normally set it via its own UAF-to-username
reverse lookup - never runs in this design. Not yet fixed; likely needs a privileged
call this port's detached process would need granted (`$SETUAI`-on-self, or similar) -
not researched yet.

### Still open

- The `SHOW USERS`/`JIB$T_USERNAME` display-name gap above.
- `SYS$SCAN_INTRUSION` still isn't wired up (break-in evasion bookkeeping).
- No `LOGIN.COM` execution, no `SYS$LOGIN`/`SYS$SCRATCH` logical names - the real home
  *directory* is now set (see section 43), but nothing else `LOGINOUT`'s usual
  environment setup would normally do.
- The pubkey-auth question raised mid-session: once a session is already pubkey-
  authenticated as a specific VMS username, this port should skip the whole
  `Username:`/`Password:` dialog and `SYS$HASH_PASSWORD` comparison entirely, going
  straight from "trusted username" to the `SYS$GETUAI` lookup + `vms_pty_spawn_dcl()` -
  not yet implemented, but the split in `vms_authenticate()` needed to support it
  (lookup logic vs. the hash-comparison step) already exists as separate, separable
  code.

## 43. Phase 3: fixed the real home-directory gap - a genuine, reproducible echo
corruption found and contained, not fully root-caused (2026-12-09)

Section 42 left `DCL.EXE` defaulting to `SYS$SYSROOT:[SYSMGR]` on login, since nothing
in this port's design ever runs `LOGINOUT`'s own UAF-based home-directory lookup.
Confirmed directly via `SHOW DEFAULT` over a real session before touching any code.

**The fix itself (works correctly, confirmed every time):** `vms_authenticate()` now
also fetches `UAI$_DEFDEV`/`UAI$_DEFDIR` via the same `SYS$GETUAI` call already used for
quotas (`vms/vms_pty.c`'s `vms_authenticate()`), and `vms_pty_read_ast()` (the real
pty's `PTD$READ` completion AST) watches for DCL's very first idle `"$ "` prompt right
after `vms_pty_spawn_dcl()`, then injects `SET DEFAULT <device>:<directory>\r` once.
Two genuine bugs found getting this working:

- **`UAI$_DEFDEV`/`UAI$_DEFDIR` are VMS counted strings, not C strings or space-padded
  fixed fields.** A raw hex dump (not guesswork) showed the real layout: one length
  byte, then exactly that many real characters, then unrelated padding - e.g.
  `05 44 55 41 31 3a ...` for `"DUA1:"` (`0x05` = length 5, then `D`,`U`,`A`,`1`,`:`).
  Earlier attempts to "trim trailing spaces" or "trim leading and trailing spaces"
  both looked plausible and both produced subtly wrong strings (`"DUA1:  [TESTSSH]"`,
  extra spaces in the middle) because they were trimming whitespace off something that
  was never a whitespace-padded string to begin with. Fixed by unpacking the
  length-prefixed format directly.
- **The "$" prompt is detected across `PTD$READ` chunk boundaries, not within one
  chunk.** A real read can split or batch DCL's output arbitrarily (confirmed directly:
  `SYLOGIN.COM`'s banner and the first prompt arrived as one combined chunk in one
  test run). `pty->setup_last2[2]` tracks the trailing two bytes seen so far across
  chunks, independent of any single chunk's own length - the per-chunk-length
  heuristic tried first was unreliable for exactly this reason.

**A design choice reversed mid-session:** the first version tried to *hide* the
injected exchange from the real user (suppress ring-buffer output until a second `"$"`
confirmed it had completed), to make it invisible. Dropped after testing showed a real
race: the client can send its own next command the moment it sees ANY exposed prompt,
which can land on the wire before this port's own suppression logic has resolved,
interleaving the client's and this port's writes on DCL's single input stream.
Letting the command be visible instead - one extra, harmless `"$ SET DEFAULT ..."` line
during login - needs no suppression and has no race of that kind to get wrong.

**A second bug, found immediately after the above: issuing the injected `PTD$WRITE`
from inside the `PTD$READ` completion AST itself corrupts a later, unrelated write.**
Isolated by direct A/B testing, not inference: with the `SET DEFAULT` injection
disabled entirely, three rapid-fire client commands sent with zero delay between them
(`SHOW TIME`, `SHOW USERS`, `LOGOUT`) came back perfectly clean, every time. With the
injection enabled - regardless of how much delay (0s to 3s) separated the client's own
*subsequent* commands - a 4-byte slice of the injected command's own text (not the
`WRITE_PAD_LEN` padding bytes; a real substring, e.g. `"UA1:"` or `"T DU"` from inside
`"SET DEFAULT DUA1:[TESTSSH]\r"`, at different offsets on different runs) reliably
resurfaces stuck to the front of the *next* client command's own echo, producing one
harmless `%DCL-W-NOLBLS` or similar DCL parse warning before that command still
executes correctly. Reproduces 100% of the time regardless of timing (ruling out a
race), stopped being a hypothesis and became a confirmed fact once the A/B test above
isolated it to "this one extra AST-context write, specifically" rather than to
anything about multiple rapid writes in general.

Deferring the actual `PTD$WRITE` out of the AST and into `vms_pty_read()` (the public,
mainline-context dispatcher - `pty->setup_stage` 2 marks it pending; the AST only sets
that flag) did not fix the corruption, but did rule out "being called from AST context"
as the mechanism. A further attempt - after sending the command, wait for the *second*
`"$"` (proof DCL had actually produced a new prompt, not just that `PTD$WRITE`'s
queueing call had returned) before letting the client write again - was tried and
dropped: when that second `"$"` wasn't recognized, the whole exchange hung instead,
which is strictly worse than the cosmetic warning it was meant to fix. **Still open,
not root-caused**: the leading candidate is some SIMH-emulated or genuine VMS `PTD$`
echo/type-ahead buffering quirk tied to the specific byte sequence of one particular
write, in the same family as section 37's `WRITE_PAD_LEN` finding - but unconfirmed.

**What shipped, and why it's the right tradeoff for now:** `vms_pty.c` as committed
blocks real client writes while `setup_stage != 0` (`vms_pty_write()`/
`vms_pty_write_ready()`), performs the deferred `SET DEFAULT` write from
`vms_pty_read()`, and opens the gate back up as soon as that write is queued (not
waiting for confirmation, per the paragraph above). The directory fix itself is
functionally correct and reproducibly verified (`SHOW DEFAULT` always reports the
account's real directory, e.g. `DUA1:[TESTSSH]`, not `SYS$SYSROOT:[SYSMGR]`); login and
logout always complete cleanly with correct accounting output, every time tested. The
one remaining symptom is cosmetic: a single extra, harmless DCL warning line, once per
login, that doesn't affect what command DCL actually executes next.
