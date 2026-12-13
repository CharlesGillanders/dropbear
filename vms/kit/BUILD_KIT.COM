$! BUILD_KIT.COM - rebuild the installable PCSI kit for the OpenVMS VAX
$! Dropbear SSH port from the currently-built, currently-proven files
$! under DUA1:[DB...]. Run this ON THE VAX after a successful
$! @DUA1:[DB.VMS]BUILD_SERVER LINK. See vms/PORTING.md section 72.
$!
$! Assumes DUA1:[DB.KIT]DROPBEAR.PCSI$DESC and
$! DUA1:[DB.KIT.MATERIAL]DROPBEAR_POSTINSTALL.COM are already in place
$! (uploaded once from vms/kit/ on the host - they don't change with
$! every rebuild, only the binaries/COM files below do).
$!
$ SET NOON
$ CREATE/DIRECTORY DUA1:[DB.KIT]
$ CREATE/DIRECTORY DUA1:[DB.KIT.MATERIAL]
$ COPY DUA1:[DB.OBJ]DROPBEAR.EXE DUA1:[DB.KIT.MATERIAL]DROPBEAR.EXE
$ COPY DUA1:[DB.VMS]VMS_DETACH_LAUNCH.EXE DUA1:[DB.KIT.MATERIAL]VMS_DETACH_LAUNCH.EXE
$ COPY DUA1:[DB.ETC]DROPBEAR_LISTEN_LOOP.COM DUA1:[DB.KIT.MATERIAL]DROPBEAR_LISTEN_LOOP.COM
$ COPY DUA1:[DB.ETC]DROPBEAR_STARTUP.COM DUA1:[DB.KIT.MATERIAL]DROPBEAR_STARTUP.COM
$! PRODUCT PACKAGE prompts "Do you want to continue? [YES]" - this COM
$! file's own SYS$INPUT is the procedure itself, so the bare YES line
$! right after answers it without needing an interactive terminal.
$ PRODUCT PACKAGE DROPBEAR /BASE=VAXVMS /PRODUCER=CGILLANDERS -
    /SOURCE=DUA1:[DB.KIT]DROPBEAR /DESTINATION=DUA1:[DB.KIT] -
    /MATERIAL=DUA1:[DB.KIT.MATERIAL] /FORMAT=SEQUENTIAL
YES
$ EXIT
