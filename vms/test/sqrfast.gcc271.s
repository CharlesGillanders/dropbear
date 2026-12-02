#NO_APP
gcc2_compiled.:
___gnu_compiled_c:
.text
	.align 1
.globl _s_mp_sqr_fast
_s_mp_sqr_fast:
	.word 0xffc
	movab -2084(sp),sp
	addl3 *4(ap),*4(ap),-2056(fp)
	movl 8(ap),r10
	cmpl 4(r10),-2056(fp)
	jgeq L1
	pushl -2056(fp)
	pushl r10
	calls $2,_mp_grow
	tstl r0
	jeql L1
	ret
L1:
	clrq -2084(fp)
	clrl -2060(fp)
	cmpl -2060(fp),-2056(fp)
	jgeq L4
L6:
	clrq r8
	subl3 $1,*4(ap),r0
	cmpl r0,-2060(fp)
	jleq L7
	movl -2060(fp),r0
L7:
	subl3 r0,-2060(fp),r1
	movl 4(ap),r11
	movl 12(r11),r10
	moval (r10)[r1],-2068(fp)
	movl 12(r11),r10
	moval (r10)[r0],-2076(fp)
	addl3 r0,$1,r2
	subl3 r1,*4(ap),-2072(fp)
	cmpl -2072(fp),r2
	jleq L8
	movl r2,-2072(fp)
L8:
	subl2 r1,r0
	incl r0
	ashl $-1,r0,r0
	cmpl -2072(fp),r0
	jleq L9
	movl r0,-2072(fp)
L9:
	clrl -2064(fp)
	cmpl -2064(fp),-2072(fp)
	jgeq L11
L13:
	movl -2068(fp),r11
	addl2 $4,-2068(fp)
	movl (r11),r2
	clrl r3
	movl *-2076(fp),r0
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
	addl2 r5,r8
	adwc r6,r9
	subl2 $4,-2076(fp)
	jaoblss -2072(fp),-2064(fp),L13
L11:
	addl2 r8,r8
	adwc r9,r9
	addl2 -2084(fp),r8
	adwc -2080(fp),r9
	movl -2060(fp),r10
	jlbs r10,L15
	ashl $-1,r10,r2
	movl 4(ap),r11
	movl 12(r11),r10
	movl (r10)[r2],r0
	clrl r1
	emul r0,r0,$0,r2
	rotl $1,r0,r5
	bicl2 $-2,r5
	addl2 r1,r5
	rotl $1,r0,r4
	bicl2 $-2,r4
	addl2 r1,r4
	mull2 r0,r4
	addl2 r4,r3
	mull2 r0,r5
	addl2 r5,r3
	addl2 r2,r8
	adwc r3,r9
L15:
	movl -2060(fp),r11
	bicl3 $-268435456,r8,-2052(fp)[r11]
	ashl $4,r9,r3
	movl $28,r2
	movb $4,r1
	extzv r2,r1,r8,r0
	bisl3 r0,r3,-2084(fp)
	extzv r2,r1,r9,-2080(fp)
	jaoblss -2056(fp),-2060(fp),L6
L4:
	movl *8(ap),r0
	addl3 *4(ap),*4(ap),*8(ap)
	movl 8(ap),r10
	movl 12(r10),r1
	clrl -2060(fp)
	cmpl -2060(fp),-2056(fp)
	jgeq L18
	subl3 $4,fp,r2
L20:
	movl -2060(fp),r11
	bicl3 $-268435456,-2048(r2)[r11],(r1)+
	jaoblss -2056(fp),-2060(fp),L20
L18:
	subl3 -2060(fp),r0,r2
	jbr L30
L27:
	clrl (r1)+
L30:
	movl r2,r0
	decl r2
	tstl r0
	jgtr L27
	pushl 8(ap)
	calls $1,_mp_clamp
	clrl r0
	ret
