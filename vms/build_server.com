$! build_server.com - Phase 3 Dropbear server build for the OpenVMS VAX port.
$!
$!   @DUA1:[DB.VMS]BUILD_SERVER                    (compile every DUA1:[DB.SRC]*.C
$!                                                   and the two DUA1:[DB.VMS]
$!                                                   server-side .C files)
$!   @DUA1:[DB.VMS]BUILD_SERVER ONE file.C         (one module, by bare name)
$!
$! All DEC C (no 64-bit arithmetic in core Dropbear - that's libtomcrypt/
$! libtommath's job, Phase 2). Objects go to DUA1:[DB.OBJ]; link is a
$! separate step (BUILD_SERVER LINK) once enough of the list compiles clean.
$! See vms/PORTING.md section 18.
$!
$ set noon
$ what = f$edit(p1, "UPCASE,TRIM")
$ if f$search("DUA1:[DB]OBJ.DIR") .eqs. "" then create/directory DUA1:[DB.OBJ]
$! BUNDLED_LIBTOM is deliberately NOT defined: it makes includes.h use a
$! quoted relative #include ("../libtomcrypt/src/headers/tomcrypt.h") that
$! DEC C can't resolve from DUA1:[DB.SRC] - angle-bracket <tomcrypt.h> finds
$! the same (flattened) header via /INCLUDE=DUA1:[DB.INC] instead (stage.sh
$! already puts every ltc/ltm header there for Phase 2).
$! LONGEXTERN disabled: libtommath's long (>31-char) names get silently
$! truncated by the linker anyway (a cosmetic warning, not a real failure -
$! Phase 2's crypto build already relies on the same truncation unremarked).
$ copt = "/INCL=(DUA1:[DB.INC],DUA1:[DB.SRC],DUA1:[DB.VMS])" -
       + " /DEF=(LOCALOPTIONS_H_EXISTS,DROPBEAR_SERVER) /WARN=DISABLE=(LONGEXTERN)" -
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
$do_src:
$ f = f$search("DUA1:[DB.SRC]*.C", 1)
$ if f .eqs. "" then goto do_vms
$ gosub compile_one
$ goto do_src
$do_vms:
$! f$search can't walk a literal comma-list of exact filenames the way it
$! walks a wildcard (that silently matched nothing every time, so these two
$! files were never actually compiled - caught only at LINK, "file not
$! found") - call compile_one on each by name directly instead.
$ f = "DUA1:[DB.VMS]VMS_PTY.C"
$ gosub compile_one
$ f = "DUA1:[DB.VMS]VMS_RANDOM.C"
$ gosub compile_one
$ f = "DUA1:[DB.VMS]VMS_SNPRINTF.C"
$ gosub compile_one
$ f = "DUA1:[DB.VMS]VMS_RELAY.C"
$ gosub compile_one
$ f = "DUA1:[DB.VMS]VMS_EXEC.C"
$ gosub compile_one
$! PORTING.md section 43: vms_setjib.mar is MACRO-32, not DEC C - no
$! compile_one (that gosub is CC-specific); assembled directly here.
$ set default DUA1:[DB.VMS]
$ macro VMS_SETJIB.MAR/OBJ=DUA1:[DB.OBJ]VMS_SETJIB.OBJ
$ sev = $status .and. 7
$ if sev .eq. 2 .or. sev .eq. 4
$ then
$   nfail = nfail + 1
$   failed = failed + " VMS_SETJIB"
$   write sys$output "%BUILD-E-FAILED, VMS_SETJIB"
$ else
$   nok = nok + 1
$ endif
$summary:
$ set default 'olddef'
$ write sys$output "BUILD SUMMARY: ''nok' compiled, ''nfail' failed:''failed'"
$ if nfail .gt. 0 then exit %x10000002
$ exit %x10000001
$!
$compile_one:
$ name = f$parse(f,,,"NAME")
$ set default 'f$parse(f,,,"DEVICE")''f$parse(f,,,"DIRECTORY")'
$ cc 'name'.C 'copt' /OBJ=DUA1:[DB.OBJ]'name'.OBJ
$! DCL's plain "IF $STATUS" only passes severities Success(1)/Information(3)
$! - a compiler Warning(0) on an otherwise clean compile (e.g. signed/
$! unsigned char mismatches, a macro redefinition) would count as a build
$! failure even though an .OBJ was produced. Only Error(2)/Severe(4) - where
$! BUILD_SERVER's own compile_one reported "No object file produced" above -
$! are real failures here.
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
$! DUA1:[DB.OBJ] holds every Phase 2 crypto .OBJ too (same flat directory,
$! all BUILD_SERVER/BUILD_CRYPTO compiles go there) - a bare *.OBJ here
$! would double up with CRYPTO.OPT's own explicit list (LINK: duplicate
$! symbols). DUA1:[DB.VMS]DROPBEAR_SERVER.TXT (stage_server.sh) names
$! exactly the server's own source files, one per line, src/NAME.c or
$! vms/NAME.c - build SERVER.OPT from their basenames instead.
$ open/read listf DUA1:[DB.VMS]DROPBEAR_SERVER.TXT
$ open/write sopt DUA1:[DB.OBJ]SERVER.OPT
$server_opt_loop:
$ read/end_of_file=server_opt_done listf line
$ i = f$locate("/", line)
$ name = f$edit(f$extract(i+1, f$length(line) - i - 3, line), "UPCASE")
$ write sopt "DUA1:[DB.OBJ]" + name + ".OBJ"
$ goto server_opt_loop
$server_opt_done:
$ close listf
$ close sopt
$! A named options file can't itself be referenced as a line inside the
$! SYS$INPUT options stream (LINK: "OPTSYNERR" on exactly that line,
$! regardless of /OPT vs /OPTIONS) - both .OPT files go on the LINK command
$! line directly instead; SYS$INPUT/OPT carries only the plain
$! shareable-image/library lines, as it already does in build_crypto.com.
$! PORTING.md section 43: SYS.STB/SELECTIVE_SEARCH resolves VMS_SETJIB.OBJ's
$! one external reference to SCH$GL_PCBVEC (the kernel's own PCB vector
$! cell - confirmed by name via SDA EXAMINE, not guessed) against the
$! system's own symbol table; it's a library-style input, so it goes with
$! the other LINK-line items, not inside the SYS$INPUT/OPT stream.
$ link/exe=DUA1:[DB.OBJ]DROPBEAR.EXE -
       DUA1:[DB.OBJ]SERVER.OPT/OPT, DUA1:[DB.OBJ]CRYPTO.OPT/OPT, -
       DUA1:[DB.OBJ]VMS_SETJIB.OBJ, SYS$SYSTEM:SYS.STB/SELECTIVE_SEARCH, -
       SYS$INPUT/OPT
SYS$LIBRARY:PTD$SERVICES_SHR/SHARE
GNU_CC:[000000]GCCLIB.OLB/LIBRARY
$! Same severity reasoning as compile_one: a LINK Warning (MULPSC on a
$! merged psect, WRNERS just echoing each module's own compile warnings)
$! still produces a usable .EXE - confirmed by DIRECTORY on DROPBEAR.EXE
$! after the first LINK that hit this - only Error/Severe are real failures.
$ sev = $status .and. 7
$ if sev .eq. 2 .or. sev .eq. 4
$ then
$   nfail = nfail + 1
$ else
$   nok = nok + 1
$ endif
$ goto summary
