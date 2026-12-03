$! DROPBEAR_LISTEN_LOOP.COM - keep the VMS Dropbear SSH port's listener
$! (NON_INETD_MODE, DEBUG_NOFORK - see vms/PORTING.md section 20) running
$! forever, one connection per DROPBEAR invocation, restarting it the
$! instant each one exits. Started once, at boot, by DROPBEAR_STARTUP.COM.
$ SET NOON
$ DROPBEAR :== $DUA1:[DB.OBJ]DROPBEAR.EXE
$LOOP:
$ DROPBEAR "-F" "-R"
$ GOTO LOOP
