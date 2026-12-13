"""
test_password_login.py - PORTING.md section 65: drives a real ssh client
against TESTSSH using password auth only (no key), to verify:
  1. A wrong password gets a clean SSH-protocol-level reject, and the
     client itself re-prompts for another try (normal SSH retry UX).
  2. The real password (never typed/read/stored by the assistant - read
     from TESTSSH_PASSWORD, set by Charles) succeeds to a real $ prompt.

Usage: TESTSSH_PASSWORD=... python3 test_password_login.py
If TESTSSH_PASSWORD is unset, only the wrong-password/retry-prompt part
of the test runs.
"""
import pexpect, os, sys

real_password = os.environ.get("TESTSSH_PASSWORD")

cmd = (
    "ssh -tt "
    "-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null "
    "-o PreferredAuthentications=password -o PubkeyAuthentication=no "
    "-o NumberOfPasswordPrompts=3 "
    "-o ConnectTimeout=15 -p 2222 testssh@localhost"
)

child = pexpect.spawn(cmd, timeout=20, encoding="utf-8")

print("=== attempt 1: deliberately wrong password ===")
i = child.expect([r"[Pp]assword:", pexpect.EOF, pexpect.TIMEOUT])
print("after connect, before=", repr(child.before))
if i != 0:
    print("FAIL: never got a Password: prompt at all")
    sys.exit(1)
child.sendline("definitely_wrong_pw_probe")

i = child.expect([r"[Pp]assword:", r"\$", pexpect.EOF, pexpect.TIMEOUT])
print("after wrong password, before=", repr(child.before))
if i == 0:
    print("=== PASS: server rejected the wrong password and the client re-prompted - clean SSH retry semantics ===")
elif i == 1:
    print("FAIL: wrong password was ACCEPTED - serious bug")
    sys.exit(1)
else:
    print("FAIL: connection dropped/timed out instead of re-prompting for another attempt, branch=", i)
    sys.exit(1)

if not real_password:
    print("=== TESTSSH_PASSWORD not set - stopping here, per the project's standing rule ===")
    child.close(force=True)
    sys.exit(0)

print("=== attempt 2: real password ===")
child.sendline(real_password)
# The fresh per-session LOGINOUT spawned for the real channel re-prints its
# own Username:/Password: prompt text as it processes the pre-staged
# credentials (vms_pty_start_password()) - that's just LOGINOUT's normal
# echo, not a second real prompt (nothing is sent in response to it). Loop
# past any number of those until a real $ or a failure shows up.
ok = False
for _ in range(5):
    i = child.expect([r"\$", r"authorization failure", r"[Pp]assword:", pexpect.EOF, pexpect.TIMEOUT], timeout=20)
    print("after real password, branch=", i, "before=", repr(child.before))
    if i == 0:
        ok = True
        break
    elif i in (1, 3, 4):
        break
    # i == 2: saw another Password: echo, keep waiting

if ok:
    print("=== PASS: real password accepted, reached a genuine $ prompt ===")
    child.send("SHOW TIME\r")
    child.expect(r"\$", timeout=15)
    print("SHOW TIME output:", repr(child.before))
    child.send("LOGOUT\r")
    child.expect(pexpect.EOF, timeout=15)
    print("after LOGOUT:", repr(child.before))
else:
    print("FAIL: real password did not succeed")
    sys.exit(1)

child.close(force=True)
