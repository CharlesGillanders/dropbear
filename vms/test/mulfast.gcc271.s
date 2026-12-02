#NO_APP
gcc2_compiled.:
___gnu_compiled_c:
.text
	.align 1
.globl _s_mp_mul_digs_fast
_s_mp_mul_digs_fast:
	.word 0xffc
	movab -2080(sp),sp
	movl 16(ap),r2
	jgeq L1
	mcoml $2,r0
	ret
L1:
	movl 12(ap),r8
	cmpl 4(r8),r2
	jgeq L2
	pushl r2
	pushl r8
	calls $2,_mp_grow
	tstl r0
	jeql L2
	ret
L2:
	addl3 *4(ap),*8(ap),r0
	movl r2,-2056(fp)
	cmpl r2,r0
	jleq L4
	movl r0,-2056(fp)
L4:
	clrq -2080(fp)
	clrl r10
	cmpl r10,-2056(fp)
	jgeq L6
L8:
	subl3 $1,*8(ap),r1
	cmpl r1,r10
	jleq L9
	movl r10,r1
L9:
	subl3 r1,r10,r0
	movl 4(ap),r11
	movl 12(r11),r8
	moval (r8)[r0],-2064(fp)
	movl 8(ap),r11
	movl 12(r11),r8
	moval (r8)[r1],-2068(fp)
	incl r1
	subl3 r0,*4(ap),-2060(fp)
	cmpl -2060(fp),r1
	jleq L10
	movl r1,-2060(fp)
L10:
	clrl -2072(fp)
	cmpl -2072(fp),-2060(fp)
	jgeq L12
L14:
	movl -2064(fp),r11
	addl2 $4,-2064(fp)
	movl (r11),r2
	clrl r3
	movl *-2068(fp),r0
	clrl r1
	emul r2,r0,$0,r5
	rotl $1,r2,r7
	bicl2 $-2,r7
	addl2 r3,r7
	rotl $1,r0,r4
	bicl2 $-2,r4
	addl2 r1,r4
	mull2 r2,r4
	addl2 r4,r6
	mull2 r0,r7
	addl2 r7,r6
	addl2 r5,-2080(fp)
	adwc r6,-2076(fp)
	subl2 $4,-2068(fp)
	jaoblss -2060(fp),-2072(fp),L14
L12:
	bicl3 $-268435456,-2080(fp),-2052(fp)[r10]
	ashl $4,-2076(fp),r5
	movl $28,r4
	movb $4,r3
	extzv r4,r3,-2080(fp),r2
	bisl3 r2,r5,r0
	extzv r4,r3,-2076(fp),r1
	movq r0,-2080(fp)
	jaoblss -2056(fp),r10,L8
L6:
	movl *12(ap),r0
	movl -2056(fp),*12(ap)
	movl 12(ap),r8
	movl 12(r8),r2
	clrl r10
	cmpl r10,-2056(fp)
	jgeq L18
	subl3 $4,fp,r1
L20:
	movl -2048(r1)[r10],(r2)+
	jaoblss -2056(fp),r10,L20
L18:
	subl3 r10,r0,r1
	jbr L30
L27:
	clrl (r2)+
L30:
	movl r1,r0
	decl r1
	tstl r0
	jgtr L27
	pushl 12(ap)
	calls $1,_mp_clamp
	clrl r0
	ret
