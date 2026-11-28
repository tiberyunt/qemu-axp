/* Kotl architecture tests. SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stddef.h>
#define RAM 0x100000000ULL
#define SYS 0x02000000ULL
#define TIMER 0x04000000ULL
#define R(c) ({register uint64_t v __asm__("$1");__asm__ volatile(".long 0x64200000 | %1":"=r"(v):"i"(c):"memory");v;})
#define W(c,v) do{register uint64_t x __asm__("$1")=(v);__asm__ volatile(".long 0x74010000 | %1"::"r"(x),"i"(c):"memory");}while(0)
#define MM(a) (*(volatile uint64_t *)(a))
#ifndef TEST_GRANULE
#define TEST_GRANULE 14
#endif
#ifndef TEST_FULL
#define TEST_FULL 0
#endif
#define G TEST_GRANULE
#define PMAF ((1ULL<<15)|(1ULL<<11)|(1ULL<<12)|(1ULL<<13)|(7ULL<<6))
extern void trap_entry(void),enter_kernel(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t),return_firmware(void);
extern const unsigned char kernel_code[],kernel_user[],kernel_end[],pal_vectors[];
static volatile unsigned expected[16],expect_count,expect_at,seen_timer,seen_ipi,seen_syscall,pal_calls;
static volatile uint64_t secondary[16];
static uint64_t user_va=0x400000;
static void putc(char c){while(!(*(volatile uint8_t *)0x10000005&32)){}*(volatile uint8_t *)0x10000000=c;__asm__ volatile("mb":::"memory");}
static void text(const char *s){while(*s){if(*s=='\n')putc('\r');putc(*s++);}}
static void hex(uint64_t v){for(int i=60;i>=0;i-=4)putc("0123456789abcdef"[(v>>i)&15]);}
static void fail(const char *s){text("FAIL: ");text(s);text(" cause=");hex(R(0x102));text(" pc=");hex(R(0x101));text(" val=");hex(R(0x103));text("\n");MM(SYS+0x100)=0x3333;for(;;){}}
static void check(int yes,const char *s){if(!yes)fail(s);text("PASS: ");text(s);text("\n");}
void *memset(void *p,int v,size_t n){unsigned char *s=p;while(n--)*s++=v;return p;}
void *memcpy(void *p,const void *q,size_t n){unsigned char *d=p;const unsigned char *s=q;while(n--)*d++=*s++;return p;}
void kotl_trap(uint64_t *regs)
{
 uint64_t cause=R(0x102),value=R(0x103),pc=R(0x101);
 if(cause==(1ULL<<63)){W(9,0);seen_ipi++;return;}
 if(cause==(1ULL<<63|1)){
  MM(TIMER+0x100)=UINT64_MAX;MM(RAM+0x600000)=1;seen_timer++;return;
 }
 if(cause==11){
  pal_calls++;
  if(value==0x9f){W(0xd,regs[16]);W(0x101,pc+4);return;}
  if(value==0x9e){regs[0]=R(0xd);W(0x101,pc+4);return;}
  if(value==0x86){W(0x101,pc+4);return;}
  if(value==0x3f){
   if(expect_at!=expect_count)fail("kernel fault sequence");
   if(regs[1]!=(TEST_FULL?3:9) || regs[2]!=(TEST_FULL?0x3f0000:0))fail("OS feature discovery");
   expected[0]=0;expected[1]=0;expected[2]=7;expect_count=TEST_FULL?15:6;expect_at=0;
   for(unsigned i=3;i<expect_count;i++)expected[i]=0;
   W(0x10f,1);W(0x101,user_va+(kernel_user-kernel_code));W(0x100,0);return;
  }
  if(value==0x83){
   if(expect_at!=expect_count)fail("user fault sequence");
   seen_syscall++;W(0x101,(uint64_t)return_firmware);W(0x100,0x300);return;
  }
  fail("unexpected PAL call");
 }
 if(expect_at>=expect_count || cause!=expected[expect_at])fail("unexpected architectural trap");
 expect_at++;W(0x101,pc+4);
}
/* Exercise queue revalidation after a live retained-region PMA update.
 * EDU emits a real requester MSI; with translation off that produces a fault. */
static void retained_queue_test(void)
{
 const uint64_t config=0x40018000,bar=0x82000000,iommu=0x30000000;
 const uint64_t fq=RAM+0x800000,iq=fq+0x100;
 if(*(volatile uint32_t *)config!=0x11e81234)return;
 *(volatile uint32_t *)(config+0x10)=bar;
 *(volatile uint16_t *)(config+4)=6;
 unsigned cap=*(volatile uint8_t *)(config+0x34);
 while(cap && *(volatile uint8_t *)(config+cap)!=5)cap=*(volatile uint8_t *)(config+cap+1);
 if(!cap)fail("EDU MSI capability");
 uint16_t flags=*(volatile uint16_t *)(config+cap+2);
 if(!(flags&128))fail("EDU MSI address width");
 *(volatile uint32_t *)(config+cap+4)=0x03f00000;
 *(volatile uint32_t *)(config+cap+8)=0;
 *(volatile uint16_t *)(config+cap+12)=9;
 *(volatile uint16_t *)(config+cap+2)=flags|1;
 memset((void *)fq,0,65536);
 MM(iommu+0x30)=fq;MM(iommu+0x38)=2;
 *(volatile uint32_t *)(bar+0x60)=1;
 if(MM(iommu+0x40)!=1 || !MM(iommu+0x18))fail("initial MSI fault queue write");
 *(volatile uint32_t *)(bar+0x64)=1;
 MM(iommu+0x48)=1;MM(iommu+0x18)=0;
 MM(iq)=1;MM(iq+24)=123;MM(iq+32)=1;MM(iq+56)=456;
 MM(iommu+0x60)=iq;MM(iommu+0x68)=2;MM(iommu+0x78)=1;
 if(MM(iommu+0x70)!=1 || MM(iommu+0x88)!=123)fail("initial invalidation queue access");
 MM(fq+32)=0x55;
 uint64_t old_region=R(0x116);
 W(0x116,fq|16|PMAF);
 *(volatile uint32_t *)(bar+0x60)=1;
 if(MM(iommu+0x40)!=1 || MM(iommu+0x50)!=1 || MM(fq+32)!=0x55)
  fail("fault queue bypassed live PAL region protection");
 MM(iommu+0x78)=2;
 if(MM(iommu+0x70)!=1 || MM(iommu+0x80)!=3)
  fail("invalidation queue bypassed live PAL region protection");
 W(0x116,old_region);MM(iommu+0x78)=2;
 if(MM(iommu+0x70)!=2 || MM(iommu+0x88)!=456)fail("protected queue retry after PMA removal");
 MM(iommu+0x38)=0;MM(iommu+0x50)=0;MM(iommu+0x18)=0;MM(iommu+0x68)=0;
 *(volatile uint32_t *)(bar+0x64)=1;
 *(volatile uint16_t *)(config+cap+2)=flags;
 check(1,"real MSI fault and invalidation queues respect live retained-PMA changes");
}
void kotl_secondary(uint64_t hart){secondary[hart]=1;__asm__ volatile("mb":::"memory");for(;;){}}
void kotl_main(uint64_t hart,const void *dtb,uint64_t argument)
{
 if(hart){kotl_secondary(hart);return;}
 (void)dtb;(void)argument;
 W(0x104,(uint64_t)trap_entry);
 check(R(0)==0 && R(0x108)==0 && R(0x122)==1,"F-mode reset and revised privileged register indices");
 check((R(0x10a)&(1ULL<<33)) && !(R(0x10a)&((1ULL<<32)|(1ULL<<34))),"legacy hardware walker advertised; optional refill/virtualization absent");
 check(R(0x10b)==1 || R(0x10b)==2 || R(0x10b)==3,"physical part discovery");
 expected[0]=0;expect_count=1;expect_at=0;
 __asm__ volatile(".long 0x04000000":::"memory");
 check(expect_at==1,"retired 0x01 ERET encoding raises reserved-opcode exception");
 /* All accesses above are physical; F never enables a page-table regime. */
 volatile uint64_t *value=(void *)(RAM+0x1000);*value=10;
 register uint64_t operand __asm__("$2")=7,address __asm__("$3")=(uint64_t)value,old __asm__("$4");
 __asm__ volatile(".long 0x104301e4":"=r"(old):"r"(operand),"r"(address):"memory");
 check(old==10 && *value==17,"new opcode 0x04 ADDQ AMO encoding");
 /* CAS: Ra is expected, old Rc is replacement, Rc receives old memory. */
 operand=17;old=99;address=(uint64_t)value;
 __asm__ volatile(".long 0x104309e4":"+r"(old):"r"(operand),"r"(address):"memory");
 check(old==17 && *value==99,"CAS expected/replacement operands match the architecture");
 operand=0x1234;address=8;
 __asm__ volatile(".long 0x14430004":"=r"(old):"r"(operand),"r"(address));
 check(old==0x3400000000000012ULL,"opcode 0x05 rotate");
 __asm__ volatile(".long 0x60004800; .long 0x60005000; .long 0x60005400":::"memory");
 check(1,"RMB, SPECB and ICSYNC MISC encodings");
 register uint64_t line __asm__("$3")=RAM+0x1000;
 __asm__ volatile(".long 0x60036c00"::"r"(line):"memory");
 check(*value==0,"CBZERO uses Rb and zeros the containing 64-byte line");
 /* Protect the vector image as immutable F-only code. Size is read-only. */
 W(0x11d,0x10000ULL|16|(1ULL<<15)|(1ULL<<11)|(1ULL<<12)|(5ULL<<6));
 W(0x109,(uint64_t)pal_vectors);W(0x10e,0x01010000);
 check(R(0x10d)==65536,"PAL region size derived from protected code PMA");
 W(0x108,TEST_FULL?2:1);
 check(R(0x108)==(TEST_FULL?2:1),"boot-fixed PAL model activation");
 expected[0]=0;expect_count=1;expect_at=0;W(0x108,TEST_FULL?1:2);
 check(expect_at==1,"active model cannot switch before reset");
 W(0x110,24|(1ULL<<15)|(7ULL<<6)|(1ULL<<11)|(1ULL<<10)|(1ULL<<9)|(1ULL<<12));
 expected[0]=0;expect_count=1;expect_at=0;W(0x11d,0);
 check(expect_at==1,"active PAL cannot be exposed by removing its last restrictive PMA");
 W(0x110,24|(1ULL<<15)|(5ULL<<6)|(1ULL<<11)|(1ULL<<12));
 if(TEST_FULL)check(R(0x10f)==1,"full-PAL activates the hardware fast path");
 W(0x10f,0);pal_calls=0;
 register uint64_t tls __asm__("$16")=0x123456;
 __asm__ volatile("call_pal 0x9f;call_pal 0x9e;call_pal 0x86":"+r"(tls)::"$0","memory");
 check(pal_calls==3 && R(0xd)==0x123456,"PAL vector table handles IMB/RDUNIQUE/WRUNIQUE when disabled");
 retained_queue_test();
 /* Construct native per-half roots, or the split legacy top-level table. */
 uint64_t alloc=RAM+0x200000;
 uint64_t *lower=(void *)alloc;alloc+=0x4000;memset(lower,0,0x4000);
 uint64_t *upper;
 if(TEST_FULL)upper=lower+512;
 else{upper=(void *)alloc;alloc+=0x4000;memset(upper,0,0x4000);}
 uint64_t kva=TEST_FULL?0xfffffc0000400000ULL:0xffff800000400000ULL;
 uint64_t vas[5]={kva,user_va,kva-0x3e0000,0x600000,0x800000};
 uint64_t pas[5]={RAM+0x400000,RAM+0x400000,0,RAM+0x600000,RAM+0x600000};
 uint64_t *code_pte=0;
 unsigned bits=TEST_FULL || G==13?10:G==12?9:11,levels=TEST_FULL || G==14?3:4;
 for(unsigned m=0;m<5;m++){
  uint64_t *table=(vas[m]>>63)?upper:lower;
  for(int level=levels-1;level>=0;level--){
   unsigned shift=G+level*bits,width=level==(int)levels-1?(TEST_FULL?9:47-shift):bits;
   uint64_t *pte=table+((vas[m]>>shift)&((1ULL<<width)-1));
   if(!level){
    *pte=TEST_FULL?((pas[m]>>13)<<32)|(m==3?0x1101:0x101)|(m==1?0x200:0):pas[m]|(m==1?0x1b:m==3?7:m==4?0x107:0xb);
    if(m==0)code_pte=pte;
   }else{
    if(!*pte){memset((void *)alloc,0,0x4000);*pte=TEST_FULL?((alloc>>13)<<32)|0x101:alloc|1;alloc+=0x4000;}
    table=(void *)(TEST_FULL?(*pte>>32)<<13:*pte&~0x3fffULL);
   }
  }
 }
 memcpy((void *)(RAM+0x400000),kernel_code,kernel_end-kernel_code);
 MM(RAM+0x600000)=0;
 W(0x11b,RAM|27|PMAF|(1ULL<<10)|(1ULL<<9));
 W(0xa,(uint64_t)lower|(TEST_FULL?6:G==12?1:G==13?2:0));
 W(0xb,(uint64_t)upper|(TEST_FULL?6:G==12?1:G==13?2:0));
 W(0x1a,0);W(0x8,3);W(9,1);
 expected[0]=TEST_FULL?4:6;expected[1]=TEST_FULL?0:4;expected[2]=0;expect_count=TEST_FULL?2:3;expect_at=0;
 MM(TIMER+0x100)=R(0x10)+24000;
 enter_kernel(kva,vas[2],user_va,vas[3],vas[4]);
 check(seen_timer==1 && seen_ipi==1,"timer/software-IPI causes and PAL return to K");
 check(seen_syscall==1 && expect_at==expect_count,"K/U privilege/page faults and native AMO memory attributes");
 if(!TEST_FULL)check((*code_pte&64) && !(*code_pte&128),"native accessed/dirty bits use positions 6 and 7");
 check(R(0xd)==0x1234,"fast TLS path retains PUNIQUE across the user round trip");
 W(0x8,0);
 uint64_t count=MM(SYS+16);
 for(unsigned i=1;i<count;i++){
  MM(SYS+0x1000+i*32)=0;MM(SYS+0x1018+i*32)=1;
  uint64_t end=R(0x10)+24000000;
  while(!secondary[i]){if(R(0x10)>end)fail("secondary PAL reset timeout");__asm__ volatile("mb":::"memory");}
 }
 check(count==1 || secondary[count-1],"secondary harts enter the active PAL reset vector");
 text("KOTL EV9 ARCHITECTURE TEST COMPLETE\n");MM(SYS+0x100)=1;for(;;){}
}
