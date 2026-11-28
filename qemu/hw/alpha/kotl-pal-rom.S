/* Minimal permissive PAL test boot agent, not UEFI. SPDX-License-Identifier: GPL-2.0-or-later */
.text
.globl _start
_start:
 lda $27,0x800($31)
 ldq $1,0($27)
 .long 0x74010109 /* FPALBASE */
 ldq $1,8($27)
 .long 0x7401010e /* FPALINFO */
 ldq $1,16($27)
 .long 0x7401010f /* FFASTPAL */
 ldq $1,24($27)
 .long 0x74010108 /* FMODEL: protected commit */
 ldq $1,0($27)
 .long 0x74010101 /* FEPC: PAL reset */
 lda $1,0x300($31)
 .long 0x74010100 /* return to F */
 ldq $16,8($27)
 clr $1
 clr $17
 clr $27
 .long 0x78000000
.org 0x100
/* Direct F-level KSI: function R16, args R17.., value R0, error R1. */
.globl ksi_entry
ksi_entry:
 clr $1
 cmpeq $16,0,$2
 bne $2,version
 cmpeq $16,1,$2
 bne $2,probe
 cmpeq $16,2,$2
 bne $2,poweroff
 cmpeq $16,3,$2
 bne $2,reset
 cmpeq $16,4,$2
 bne $2,putc
 cmpeq $16,5,$2
 bne $2,getc
 cmpeq $16,6,$2
 bne $2,time
 cmpeq $16,7,$2
 bne $2,start
 cmpeq $16,10,$2
 bne $2,status
 cmpeq $16,11,$2
 bne $2,timer
 cmpeq $16,12,$2
 bne $2,ipi
 cmpeq $16,13,$2
 bne $2,fence
 cmpeq $16,14,$2
 bne $2,icsync
 lda $1,-2($31)
 clr $0
 ret $31,($26),1
version:
 ldah $0,1($31)
 ret $31,($26),1
probe:
 clr $0
 cmpult $17,16,$2
 beq $2,done
 lda $2,1($31)
 sll $2,$17,$2
 lda $3,0x7cff($31)
 and $2,$3,$2
 cmpult $31,$2,$0
 ret $31,($26),1
poweroff:
 lda $2,1($31)
 br $31,power
reset:
 lda $2,2($31)
power:
 ldah $3,0x200($31)
 stq $2,0x100($3)
 br $31,.
putc:
 ldah $3,0x1000($31)
1: ldbu $2,5($3)
 and $2,32,$2
 beq $2,1b
 stb $17,0($3)
 clr $0
 ret $31,($26),1
getc:
 ldah $3,0x1000($31)
 lda $0,-1($31)
 ldbu $2,5($3)
 and $2,1,$2
 beq $2,done
 ldbu $0,0($3)
 ret $31,($26),1
time:
 .long 0x64000010 /* PTIME -> R0 */
 ret $31,($26),1
start:
 ldah $3,0x200($31)
 ldq $2,16($3)
 cmpult $17,$2,$2
 beq $2,invalid
 sll $17,5,$2
 addq $3,$2,$3
 stq $18,0x1000($3)
 stq $19,0x1008($3)
 lda $2,1($31)
 stq $2,0x1018($3)
 ldq $2,0x1010($3)
 beq $2,invalid
 clr $0
 ret $31,($26),1
status:
 ldah $3,0x200($31)
 ldq $2,16($3)
 cmpult $17,$2,$2
 beq $2,invalid
 sll $17,5,$2
 addq $3,$2,$3
 ldq $0,0x1010($3)
 ret $31,($26),1
timer:
 .long 0x64400000 /* PHARTID -> R2 */
 ldah $3,0x400($31)
 sll $2,3,$2
 addq $3,$2,$3
 stq $17,0x100($3)
 clr $0
 ret $31,($26),1
ipi:
 ldah $3,0x200($31)
 ldq $2,16($3)
 cmpult $17,$2,$2
 beq $2,invalid
 ldah $3,0x400($31)
 sll $17,3,$2
 addq $3,$2,$3
 lda $2,1($31)
 stq $2,0x1000($3)
 clr $0
 ret $31,($26),1
fence:
 lda $2,1($31)
 br $31,remote
icsync:
 lda $2,2($31)
remote:
 ldah $3,0x200($31)
 stq $2,0x6000($3)
 clr $0
 ret $31,($26),1
invalid:
 lda $1,-3($31)
 clr $0
done:
 ret $31,($26),1
.org 0x800
.quad 0,0,0,0
.section .note.GNU-stack,"",@progbits
