$! DROPBEAR_POSTINSTALL.COM - PCSI post-install guidance for the OpenVMS
$! VAX Dropbear SSH port (vms/PORTING.md section 72).
$!
$! Deliberately does NOT start the listener and does NOT generate the
$! entropy seed file itself: vms/vms_random.c's own header comment is
$! explicit that DROPBEAR_SEED.DAT must hold REAL, HOST-SOURCED entropy
$! before the server is ever exposed to a network (vms/PORTING.md sections
$! 12 and 18 explain why), not VMS-only jitter - generating a weaker seed
$! here just to make this script "complete" would quietly undercut that,
$! which is exactly what CLAUDE.md's security-honesty rule says not to do.
$! Printing clear instructions instead keeps that decision in the open.
$!
$ ON ERROR THEN GOTO DONE
$ root = F$TRNLNM("PCSI$DESTINATION")
$ etc_dir = root - "]" + ".ETC]"
$ WRITE SYS$OUTPUT ""
$ WRITE SYS$OUTPUT "Dropbear SSH (VAX port) installed under ''root'."
$ WRITE SYS$OUTPUT ""
$ WRITE SYS$OUTPUT "Before starting the listener for the first time:"
$ WRITE SYS$OUTPUT ""
$ WRITE SYS$OUTPUT "  1. Seed the entropy file with REAL, host-sourced random data - this"
$ WRITE SYS$OUTPUT "     is a hard requirement, not optional hardening (vms_random.c"
$ WRITE SYS$OUTPUT "     refuses to run on a missing seed file rather than fall back to"
$ WRITE SYS$OUTPUT "     weaker VMS-only jitter):"
$ WRITE SYS$OUTPUT "       from the host, e.g.:"
$ WRITE SYS$OUTPUT "         head -c 32 /dev/urandom > seed.dat"
$ WRITE SYS$OUTPUT "         vaxctl put --binary seed.dat ''etc_dir'DROPBEAR_SEED.DAT"
$ WRITE SYS$OUTPUT "         shred -u seed.dat   (or equivalent secure delete)"
$ WRITE SYS$OUTPUT "     Protect the result SYSTEM/owner-only, same as a host key."
$ WRITE SYS$OUTPUT ""
$ WRITE SYS$OUTPUT "  2. Add a call to ''etc_dir'DROPBEAR_STARTUP.COM from your own"
$ WRITE SYS$OUTPUT "     SYLOGIN.COM, guarded to run once per boot - see vms/PORTING.md"
$ WRITE SYS$OUTPUT "     section 27 for why SYSTARTUP_VMS.COM itself can't be used for"
$ WRITE SYS$OUTPUT "     this on this port."
$ WRITE SYS$OUTPUT ""
$ WRITE SYS$OUTPUT "  3. The RSA host key generates itself on first run (dropbear -R,"
$ WRITE SYS$OUTPUT "     already built into DROPBEAR_LISTEN_LOOP.COM) - nothing to do."
$ WRITE SYS$OUTPUT ""
$ WRITE SYS$OUTPUT "This port assumes absolute paths compiled into DROPBEAR.EXE itself"
$ WRITE SYS$OUTPUT "(RSA_PRIV_FILENAME, the DBRANDOM_SEED logical target - see"
$ WRITE SYS$OUTPUT "vms/localoptions.h). Installing to a destination other than the one"
$ WRITE SYS$OUTPUT "this kit was built against needs a source rebuild, not just a"
$ WRITE SYS$OUTPUT "different /DESTINATION at install time."
$ WRITE SYS$OUTPUT ""
$DONE:
$ EXIT
