$! build_detach_launch.com - builds vms_detach_launch.c (PORTING.md section
$! 61) - a small, standalone DEC C tool, not part of the main Dropbear
$! server build (vms/lists/dropbear_server.txt). No PTD$ calls, so no
$! PTD$SERVICES_SHR options file is needed, unlike the probes in
$! probes_pty/.
$!
$!   @DUA1:[DB.VMS]BUILD_DETACH_LAUNCH
$!
$ SET NOON
$ CC/INCL=(DUA1:[DB.INC]) DUA1:[DB.VMS]VMS_DETACH_LAUNCH.C
$ sev = $status .and. 7
$ if sev .eq. 2 .or. sev .eq. 4
$ then
$   write sys$output "COMPILE FAILED"
$   exit
$ endif
$ LINK VMS_DETACH_LAUNCH
$ sev = $status .and. 7
$ if sev .eq. 2 .or. sev .eq. 4
$ then
$   write sys$output "LINK FAILED"
$   exit
$ endif
$ write sys$output "BUILD OK"
