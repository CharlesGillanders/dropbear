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
$! IMPORTANT: /INPUT=NLA0:/OUTPUT=... below is not optional even here. A
$! SPAWNed subprocess without it shares the parent's own terminal for its
$! SYS$INPUT/SYS$OUTPUT, and DROPBEAR_LISTEN_LOOP.COM never exits - fine
$! interactively (where the parent's terminal survives the login), fatal if
$! this were ever run from a context whose terminal goes away (section 22
$! originally found this wedging SYSTARTUP_VMS.COM's own console solid).
$!
$ IF F$TRNLNM("DROPBEAR_SSH_STARTED") .NES. "" THEN EXIT
$ DEFINE/SYSTEM/EXEC DROPBEAR_SSH_STARTED "1"
$ DEFINE/SYSTEM/EXEC DBRANDOM_SEED DUA1:[DB.ETC]
$ IF F$SEARCH("DUA1:[DB.OBJ]DROPBEAR.EXE") .EQS. "" THEN EXIT
$ IF F$SEARCH("DUA1:[DB.ETC]DROPBEAR_SEED.DAT") .EQS. "" THEN EXIT
$ SPAWN/NOWAIT/NOLOG/INPUT=NLA0:/OUTPUT=DUA1:[DB.ETC]DROPBEAR_LISTEN.LOG/PROCESS="DROPBEAR_SSH" @DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM
$ EXIT
