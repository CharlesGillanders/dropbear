#!/usr/bin/env python3
"""Reproduces the real-keystroke LOGINOUT pty hang (PORTING.md section 28)
against the throwaway TESTSSH account, without any human typing.

Needs: pexpect, a VAX session with TESTSSH's AUTHORIZED_KEYS wired up
(dropbear/vms/PORTING.md section 28), and TESTSSH enabled in AUTHORIZE
(/FLAGS=NODISUSER - it's left disabled between tests).

The TESTSSH password is never stored here - pass it via the TESTSSH_PASSWORD
env var (set it yourself; this project's own standing rule is to never have
an assistant type/read/store real or test VMS passwords in a file).

Usage: TESTSSH_PASSWORD=... real_login_repro.py <private-key-path> [--slow]
"""
import os
import sys
import time

import pexpect

KEY = sys.argv[1]
PASSWORD = os.environ["TESTSSH_PASSWORD"]
SLOW = "--slow" in sys.argv[2:]
CMD = (
    f"ssh -tt -i {KEY} -o StrictHostKeyChecking=no "
    "-o UserKnownHostsFile=/dev/null -p 2222 TESTSSH@127.0.0.1"
)


def slow_send(child, s, delay=0.3):
    for ch in s:
        child.send(ch)
        time.sleep(delay)


def main():
    print("RUNNING:", CMD)
    child = pexpect.spawn(CMD, timeout=90, encoding="utf-8", codec_errors="replace")
    child.logfile = sys.stdout

    idx = child.expect(["Username:", pexpect.EOF, pexpect.TIMEOUT])
    print("\n--- got Username prompt, idx", idx)
    if idx != 0:
        child.close(force=True)
        return

    send = (lambda s: slow_send(child, s)) if SLOW else (lambda s: child.send(s))
    send("TESTSSH")
    time.sleep(0.5)
    child.send("\r")

    idx2 = child.expect(["Password:", pexpect.EOF, pexpect.TIMEOUT], timeout=30)
    print("\n--- after username, idx2", idx2)
    if idx2 == 0:
        time.sleep(1)
        send(PASSWORD)
        time.sleep(0.5)
        child.send("\r")
        idx3 = child.expect([pexpect.EOF, pexpect.TIMEOUT], timeout=60)
        print("\n--- after password, idx3", idx3)

    time.sleep(2)
    print("\n--- ALIVE:", child.isalive())
    child.close(force=True)


if __name__ == "__main__":
    main()
