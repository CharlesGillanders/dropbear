$! DROPBEAR_STARTUP.COM - system-wide setup for the VMS Dropbear SSH port,
$! run once from SYSTARTUP_VMS.COM (same pattern as vmsconf/systartup_vms.com's
$! existing GNU_CC block). Two things:
$!   1. The entropy seed file's logical name (vms/PORTING.md sections 12/19) -
$!      previously only ever DEFINEd interactively, lost on every reboot.
$!   2. The listener itself (section 20), via SPAWN/NOWAIT rather than a
$!      batch queue - this system's job queue manager isn't running
$!      (SHOW QUEUE/BATCH: "system job queue manager is not running"), and
$!      starting it is a separate, bigger decision than this port needs to
$!      make on its own. SPAWN/NOWAIT from SYSTARTUP_VMS.COM is a standard
$!      VMS idiom for exactly this - the subprocess outlives STARTUP once it
$!      exits, same as a detached process would.
$!
$! IMPORTANT: /INPUT=NLA0:/OUTPUT=... below is not optional. Without it, the
$! spawned subprocess shares SYSTARTUP_VMS.COM's own terminal (OPA0, the
$! physical console, at boot time) for its SYS$INPUT/SYS$OUTPUT - fine for a
$! short-lived utility, but DROPBEAR_LISTEN_LOOP.COM never exits, so it holds
$! that channel open indefinitely. First try (2026-12-03) wedged the console
$! completely: SYSTARTUP_VMS.COM never returned, so STARTUP.COM never
$! finished and OPA0 never offered a login prompt at all (confirmed: pressing
$! Return produced nothing). Recovered only via `vaxctl stop --force`
$! (console unusable - the one documented exception to never using it). See
$! PORTING.md section 22.
$!
$! TEMPORARILY DISABLED (2026-12-03): the SPAWN below caused a genuine CPU
$! busy-loop on real automatic boot (confirmed via flat host-level I/O byte
$! counters on an actively-CPU-busy SIMH process - not disk work, not a
$! console wait). Root cause not yet found; re-enable only after it is. See
$! PORTING.md section 22.
$!
$ DEFINE/SYSTEM/EXEC DBRANDOM_SEED DUA1:[DB.ETC]
$ IF F$SEARCH("DUA1:[DB.OBJ]DROPBEAR.EXE") .EQS. "" THEN EXIT
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_SEED.DAT") .EQS. "" THEN EXIT
$!$ SPAWN/NOWAIT/NOLOG/INPUT=NLA0:/OUTPUT=DUA1:[DB.ETC]DROPBEAR_LISTEN.LOG/PROCESS="DROPBEAR_SSH" @DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM
$ EXIT
