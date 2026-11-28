/* Architectural transport test, not an OS PAL implementation. SPDX-License-Identifier: MIT */
.text
.globl _start
.ent _start
_start:
 br $27,1f
1: ldgp $29,0($27)
 ldah $30,0x10e
 sll $16,14,$1
 subq $30,$1,$30
 bne $16,3f
 lda $1,__bss_start
 lda $2,__bss_end
2: cmpult $1,$2,$3
 beq $3,3f
 stq $31,0($1)
 addq $1,8,$1
 br $31,2b
3: lda $27,kotl_main
 jsr $26,($27),kotl_main
 br $31,.
.end _start
.globl trap_entry
.ent trap_entry
trap_entry:
 .set noat
 lda $30,-256($30)
 stq $0,0($30)
 stq $1,8($30)
 stq $2,16($30)
 stq $3,24($30)
 stq $4,32($30)
 stq $5,40($30)
 stq $6,48($30)
 stq $7,56($30)
 stq $8,64($30)
 stq $9,72($30)
 stq $10,80($30)
 stq $11,88($30)
 stq $12,96($30)
 stq $13,104($30)
 stq $14,112($30)
 stq $15,120($30)
 stq $16,128($30)
 stq $17,136($30)
 stq $18,144($30)
 stq $19,152($30)
 stq $20,160($30)
 stq $21,168($30)
 stq $22,176($30)
 stq $23,184($30)
 stq $24,192($30)
 stq $25,200($30)
 stq $26,208($30)
 stq $27,216($30)
 stq $28,224($30)
 stq $29,232($30)
 mov $30,$16
 br $27,1f
1: ldgp $29,0($27)
 lda $27,kotl_trap
 jsr $26,($27),kotl_trap
 ldq $0,0($30)
 ldq $1,8($30)
 ldq $2,16($30)
 ldq $3,24($30)
 ldq $4,32($30)
 ldq $5,40($30)
 ldq $6,48($30)
 ldq $7,56($30)
 ldq $8,64($30)
 ldq $9,72($30)
 ldq $10,80($30)
 ldq $11,88($30)
 ldq $12,96($30)
 ldq $13,104($30)
 ldq $14,112($30)
 ldq $15,120($30)
 ldq $16,128($30)
 ldq $17,136($30)
 ldq $18,144($30)
 ldq $19,152($30)
 ldq $20,160($30)
 ldq $21,168($30)
 ldq $22,176($30)
 ldq $23,184($30)
 ldq $24,192($30)
 ldq $25,200($30)
 ldq $26,208($30)
 ldq $27,216($30)
 ldq $28,224($30)
 ldq $29,232($30)
 lda $30,256($30)
 .long 0x78000000
 .set at
.end trap_entry
.globl enter_kernel,return_firmware
.ent enter_kernel
enter_kernel:
 mov $16,$1
 .long 0x74010101 /* FEPC */
 lda $1,0x101
 .long 0x74010100 /* FSTATUS K, IE */
 .long 0x78000000
return_firmware:
 ret $31,($26),1
.end enter_kernel
.globl kernel_code,kernel_user,kernel_end
.balign 16
kernel_code:
1: ldq $1,0($19)
 beq $1,1b
#if !TEST_FULL
 .long 0x105401e4 /* AMO on a device-attributed RAM alias must fault */
#endif
 ldq $1,0($17) /* K cannot read an F-only physical alias */
 .long 0x64200000 /* K cannot read even PHARTID with PR_READ */
 implver $1
 lda $2,0x3f
 sll $2,16,$2
 amask $2,$2
 call_pal 0x3f
kernel_user:
 .long 0x64200010 /* U cannot PR_READ PTIME */
 call_pal 0x00 /* U cannot issue privileged CALL_PAL */
 stq $31,0($18) /* U executable read-only page */
 .long 0x6c200000 /* PLD from U is forbidden */
 .long 0x7c200000 /* PST from U is forbidden */
 .long 0x78000000 /* XRET from U is forbidden */
#if TEST_FULL
 .long 0x104301e4 /* EV9 AMO hidden, irrespective of its operands */
 .long 0x14430004 /* EV9 BITM hidden */
 .long 0x60004800 /* RMB hidden */
 .long 0x60005000 /* SPECB hidden */
 .long 0x60005400 /* ICSYNC hidden */
 .long 0x60036000 /* CBCLEAN hidden */
 .long 0x60036400 /* CBINVAL hidden */
 .long 0x60036800 /* CBFLUSH hidden */
 .long 0x60036c00 /* CBZERO hidden */
#endif
 lda $16,0x1234
 call_pal 0x9f
 call_pal 0x9e
 lda $1,0x1234
 cmpeq $0,$1,$1
 bne $1,2f
 call_pal 0x81
2: call_pal 0x83
 br $31,.
kernel_end:
.globl pal_secondary
pal_secondary:
 mov $17,$16
 ldah $30,0x10e
 sll $16,14,$1
 subq $30,$1,$30
 br $27,1f
1: ldgp $29,0($27)
 lda $27,kotl_secondary
 jsr $26,($27),kotl_secondary
 br $31,.
.section .palvectors,"ax"
.globl pal_vectors
pal_vectors:
 br $31,pal_secondary
.org 0x100
 br $31,trap_entry
.org 0x200
 br $31,trap_entry
.org 0x300
 br $31,trap_entry
.org 0x400
 br $31,trap_entry
.org 0x2000
.rept 128
 br $31,trap_entry
 .space 60
.endr
.section .note.GNU-stack,"",@progbits
