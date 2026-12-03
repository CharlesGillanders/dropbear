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
$ DEFINE/SYSTEM/EXEC DBRANDOM_SEED DUA1:[DB.ETC]
$ IF F$SEARCH("DUA1:[DB.OBJ]DROPBEAR.EXE") .EQS. "" THEN EXIT
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_SEED.DAT") .EQS. "" THEN EXIT
$ SPAWN/NOWAIT/NOLOG/PROCESS="DROPBEAR_SSH" @DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM
$ EXIT
