$! build_client.com - SSH client build for the OpenVMS VAX port
$! (vms/PORTING.md section 73).
$!
$!   @DUA1:[DB.VMS]BUILD_CLIENT                    (compile every file in
$!                                                   DUA1:[DB.VMS]DROPBEAR_CLIENT.TXT)
$!   @DUA1:[DB.VMS]BUILD_CLIENT ONE file.C         (one module, by bare name)
$!   @DUA1:[DB.VMS]BUILD_CLIENT LINK
$!
$! Mirrors build_server.com's shape exactly, but into a SEPARATE object
$! directory (DUA1:[DB.OBJC]): several files (common-session.c, packet.c,
$! netio.c, ...) are shared with the server build by source, but compile to
$! different .OBJ content once DROPBEAR_CLIENT vs DROPBEAR_SERVER is defined
$! - they can't share DUA1:[DB.OBJ]'s copies. Links against the same, already-
$! built DUA1:[DB.OBJ]CRYPTO.OPT (crypto code doesn't vary by client/server).
$!
$ set noon
$ what = f$edit(p1, "UPCASE,TRIM")
$ if f$search("DUA1:[DB]OBJC.DIR") .eqs. "" then create/directory DUA1:[DB.OBJC]
$ copt = "/INCL=(DUA1:[DB.INC],DUA1:[DB.SRC],DUA1:[DB.VMS])" -
       + " /DEF=(LOCALOPTIONS_H_EXISTS,DROPBEAR_CLIENT) /WARN=DISABLE=(LONGEXTERN)" -
       + " /EXTERN=COMMON"
$ olddef = f$environment("DEFAULT")
$ nok = 0
$ nfail = 0
$ failed = ""
$ if what .eqs. "ONE"
$ then
$   f = p2
$   gosub compile_one
$   goto summary
$ endif
$ if what .eqs. "LINK" then goto do_link
$ open/read listf DUA1:[DB.VMS]DROPBEAR_CLIENT.TXT
$do_list:
$ read/end_of_file=do_list_done listf line
$ i = f$locate("/", line)
$ dir = f$extract(0, i, line)
$ name = f$edit(f$extract(i+1, f$length(line) - i - 3, line), "UPCASE")
$ if dir .eqs. "src" then f = "DUA1:[DB.SRC]" + name + ".C"
$ if dir .eqs. "vms" then f = "DUA1:[DB.VMS]" + name + ".C"
$ gosub compile_one
$ goto do_list
$do_list_done:
$ close listf
$summary:
$ set default 'olddef'
$ write sys$output "BUILD SUMMARY: ''nok' compiled, ''nfail' failed:''failed'"
$ if nfail .gt. 0 then exit %x10000002
$ exit %x10000001
$!
$compile_one:
$ name = f$parse(f,,,"NAME")
$ set default 'f$parse(f,,,"DEVICE")''f$parse(f,,,"DIRECTORY")'
$ cc 'name'.C 'copt' /OBJ=DUA1:[DB.OBJC]'name'.OBJ
$ sev = $status .and. 7
$ if sev .eq. 2 .or. sev .eq. 4
$ then
$   nfail = nfail + 1
$   failed = failed + " " + name
$   write sys$output "%BUILD-E-FAILED, ''name'"
$ else
$   nok = nok + 1
$ endif
$ return
$!
$do_link:
$ open/read listf DUA1:[DB.VMS]DROPBEAR_CLIENT.TXT
$ open/write copt2 DUA1:[DB.OBJC]CLIENT.OPT
$client_opt_loop:
$ read/end_of_file=client_opt_done listf line
$ i = f$locate("/", line)
$ name = f$edit(f$extract(i+1, f$length(line) - i - 3, line), "UPCASE")
$ write copt2 "DUA1:[DB.OBJC]" + name + ".OBJ"
$ goto client_opt_loop
$client_opt_done:
$ close listf
$ close copt2
$ link/exe=DUA1:[DB.OBJC]DBCLIENT.EXE -
       DUA1:[DB.OBJC]CLIENT.OPT/OPT, DUA1:[DB.OBJ]CRYPTO.OPT/OPT
$ sev = $status .and. 7
$ if sev .eq. 2 .or. sev .eq. 4
$ then
$   nfail = nfail + 1
$ else
$   nok = nok + 1
$ endif
$ goto summary
