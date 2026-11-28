/* PAL reset ABI / developer KSI regression. SPDX-License-Identifier: MIT */
.text
.set noat
.globl _start
_start:
/* Every integer register except Info must be zero on primary PAL reset. */
.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,19,20,21,22,23,24,25,26,27,28,29,30
 bne $\n,failed
.endr
 bne $17,secondary
 bne $18,failed
 bis $16,$16,$9
 ldq $30,48($9)
 ldah $30,1($30)
 subq $30,16,$30
 .long 0x64200108 /* FMODEL -> R1 */
 lda $2,TEST_MODEL($31)
 cmpeq $1,$2,$2
 beq $2,failed
 .long 0x6420010f /* FFASTPAL -> R1 */
 lda $2,TEST_FAST($31)
 cmpeq $1,$2,$2
 beq $2,failed
 .long 0x6420010c /* FPALID -> R1 */
 lda $2,0x180($9)
 cmpeq $1,$2,$2
 beq $2,failed
 ldq $1,16($9)
 cmpeq $1,4,$2
 beq $2,failed
 ldq $10,96($9) /* retained direct KSI entry */
 clr $16
 jsr $26,($10),0
 ldah $2,1($31)
 cmpeq $0,$2,$2
 beq $2,failed
 bne $1,failed
 lda $16,1($31)
 lda $17,15($31) /* MODEL_SELECT deliberately not exposed */
 jsr $26,($10),0
 bne $0,failed
 lda $16,1($31)
 lda $17,4($31)
 jsr $26,($10),0
 beq $0,failed
 lda $16,6($31)
 jsr $26,($10),0
 bne $1,failed
 lda $16,13($31)
 jsr $26,($10),0
 bne $1,failed
 lda $16,14($31)
 jsr $26,($10),0
 bne $1,failed
 /* Start another hart: it must receive PAL reset, rather than entry=0. */
 lda $16,7($31)
 lda $17,1($31)
 clr $18
 clr $19
 jsr $26,($10),0
 bne $1,failed
 ldq $12,48($9)
 lda $13,24($31)
 sll $13,20,$13
 .long 0x64200010
 addq $13,$1,$13
wait_secondary:
 mb
 ldq $2,8($12)
 bne $2,secondary_done
 .long 0x64200010
 cmpult $1,$13,$2
 bne $2,wait_secondary
 br $31,failed
secondary_done:
 cmpeq $2,1,$2
 beq $2,failed
 br $11,good
 .asciz "PAL IMAGE HANDOFF PASS\n"
.balign 4
good:
 br $31,print
secondary:
 cmpeq $17,1,$1
 beq $1,failed
 cmpeq $18,1,$1
 beq $1,failed
 ldq $2,48($16)
 stq $17,8($2)
 mb
 br $31,.
failed:
 br $11,bad
 .asciz "PAL IMAGE HANDOFF FAIL\n"
.balign 4
bad:
 ldah $10,0($31)
 lda $10,0x100($10)
print:
 ldbu $17,0($11)
 beq $17,finish
 lda $16,4($31)
 jsr $26,($10),0
 lda $11,1($11)
 br $31,print
finish:
 lda $16,2($31)
 jsr $26,($10),0
 br $31,.
.section .note.GNU-stack,"",@progbits
