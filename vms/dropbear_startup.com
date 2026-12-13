$! DROPBEAR_STARTUP.COM - system-wide setup for the VMS Dropbear SSH port.
$!
$! HISTORY: originally run from SYSTARTUP_VMS.COM (same pattern as
$! vmsconf/systartup_vms.com's existing GNU_CC block). That caused a genuine
$! CPU busy-loop inside the VMS kernel itself on every real automatic boot,
$! never reproduced by any interactive test (PORTING.md sections 23-26: ruled
$! out no controlling terminal, disk-rebuild/mount state, SPAWN timing, and
$! privilege differences as the cause - the real differentiator is something
$! specific to SYSTARTUP_VMS.COM's own process identity, still unidentified).
$!
$! WORKAROUND (2026-12-03, PORTING.md section 27): run this from SYLOGIN.COM
$! instead - triggered by the first interactive login after boot, which
$! `vaxctl start`'s own automatic SYSTEM login always provides, so this is
$! still effectively automatic in practice. Interactive SPAWN with this exact
$! I/O redirection has been directly verified healthy multiple times
$! (sections 25-26) - this sidesteps the still-unexplained SYSTARTUP_VMS.COM
$! context bug rather than fixing it.
$!
$! Guarded by DROPBEAR_SSH_STARTED so SYLOGIN.COM (which runs on *every*
$! login) only spawns the listener once per boot, not once per login.
$!
$! CHANGED (2026-12-11, PORTING.md section 61): DCL SPAWN always creates a
$! SUBPROCESS, sharing this job (today, SYSTEM's own interactive login) -
$! which breaks SYS$PERSONA_ASSUME (section 60's pubkey-no-password
$! mechanism) with SS$_NOCHJIB the instant the listener actually needs it,
$! confirmed by a real failed end-to-end test. VMS_DETACH_LAUNCH.EXE
$! (vms/vms_detach_launch.c) replaces SPAWN with SYS$CREPRC/PRC$M_DETACH -
$! the listener is now a genuinely detached process, its own job, so a
$! later SYS$PERSONA_ASSUME inside it has no sibling process to conflict
$! with. DROPBEAR_LISTEN_LOOP.COM is passed as the new process's SYS$INPUT
$! directly (no "@") - the same "a batch job's SYS$INPUT is its own
$! submitted command file" idiom VMS batch queues use, since this system's
$! batch queue manager is disabled (section 20).
$!
$ IF F$TRNLNM("DROPBEAR_SSH_STARTED") .NES. "" THEN EXIT
$ DEFINE/SYSTEM/EXEC DROPBEAR_SSH_STARTED "1"
$ DEFINE/SYSTEM/EXEC DBRANDOM_SEED DUA1:[DB.ETC]
$ IF F$SEARCH("DUA1:[DB.OBJ]DROPBEAR.EXE") .EQS. "" THEN EXIT
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_SEED.DAT") .EQS. "" THEN EXIT
$ IF F$SEARCH("DUA1:[DB.VMS]VMS_DETACH_LAUNCH.EXE") .EQS. "" THEN EXIT
$! A plain foreign-command call, not SPAWN/RUN: VMS_DETACH_LAUNCH.EXE's own
$! job is just the one SYS$CREPRC call (synchronous, near-instant) that
$! creates the real persistent detached process - unlike the old SPAWN
$! line, there is no long-running thing to background here.
$ VMS_DETACH_LAUNCH :== $DUA1:[DB.VMS]VMS_DETACH_LAUNCH.EXE
$ VMS_DETACH_LAUNCH "DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM" "DUA1:[DB.ETC]DROPBEAR_LISTEN.LOG"
$ EXIT
