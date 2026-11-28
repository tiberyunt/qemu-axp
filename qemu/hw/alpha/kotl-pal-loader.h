/* Permissive PAL developer boot path. Not a substitute for production UEFI
 * signature policy or its ExitBootServices handoff. SPDX-License-Identifier: GPL-2.0-or-later */
#include "kotl-pal-rom.h"
static void pal_image_error(const char *reason)
{
    error_report("Kotl PAL image rejected: %s", reason);
    exit(1);
}
static bool pal_zeros(const uint8_t *data, uint64_t first, uint64_t last)
{
    for (uint64_t i=first;i<last;i++) if (data[i]) return false;
    return true;
}
static uint64_t pal_align(uint64_t address,uint64_t alignment)
{
    return (address+alignment-1)&~(alignment-1);
}
static void load_pal_test_image(KotlState *s, MachineState *machine)
{
    if(!s->pal_image)return;
    if(machine->firmware || machine->kernel_filename || machine->initrd_filename)
        pal_image_error("pal-image is a standalone test boot; do not combine with bios/kernel/initrd");
    g_autofree char *file=NULL;gsize bytes=0;GError *error=NULL;
    if(!g_file_get_contents(s->pal_image,&file,&bytes,&error)) {
        error_report("PAL image read failed: %s",error->message);g_error_free(error);exit(1);
    }
    uint8_t *data=(void *)file;
    if(bytes<0xc0 || bytes>8*MiB || memcmp(data,"KPAL",4) || lduw_le_p(data+4)!=1)
        pal_image_error("header, magic, version or file size");
    uint64_t header=lduw_le_p(data+6),personality=ldl_le_p(data+8),ppi=ldl_le_p(data+12);
    uint64_t flags=ldl_le_p(data+28),features=ldq_le_p(data+32),load=ldq_le_p(data+40);
    uint64_t per_hart=ldq_le_p(data+48),alignment=ldq_le_p(data+56);
    uint64_t payload=ldl_le_p(data+64),size=ldl_le_p(data+68),hash=ldl_le_p(data+72);
    uint64_t signature=ldl_le_p(data+124),signature_size=ldl_le_p(data+128);
    unsigned model=s->model&&!strcmp(s->model,"full-pal")?2:1;
    if(header<0xc0 || header%64 || header>bytes || ppi!=0x10000 ||
       (personality>3 && personality<0x80000000ULL) || (flags&~0x7bULL) ||
       !(flags&0x60) || !(flags&(model==1?32:64)) ||
       (model==2 && !(flags&2)) || hash!=1)
        pal_image_error("unsupported PPI/personality/model/flags/hash algorithm");
    if((features&~(EV9_NATIVE_FEATURES|(1ULL<<33))) || (flags&8))
        pal_image_error("required hardware capability/software refill unavailable");
    if(((flags&1)||model==2) && machine->smp.threads!=1)
        pal_image_error("image/model requires SMT off; use threads=1");
    if(!load || load>4*MiB || load%65536 || alignment<65536 ||
       !is_power_of_2(alignment) || alignment>machine->ram_size ||
       !size || size>load || payload<header || payload>bytes || size>bytes-payload ||
       per_hart>machine->ram_size/machine->smp.cpus)
        pal_image_error("payload/load/alignment/per-hart bounds");
    if(!pal_zeros(data,132,header) || !pal_zeros(data,header,payload))
        pal_image_error("nonzero reserved header bytes or padding");
    uint64_t end=payload+size;
    if(signature_size) {
        if(signature<end || signature>bytes || signature_size>bytes-signature ||
           signature+signature_size!=bytes || !pal_zeros(data,end,signature))
            pal_image_error("overlapping/truncated signature range or padding");
    } else if(signature || end!=bytes)pal_image_error("unsigned image range/trailing bytes");
    uint8_t expected[48],digest[48];memcpy(expected,data+76,48);
    memset(data+76,0,56);
    GChecksum *checksum=g_checksum_new(G_CHECKSUM_SHA384);
    g_checksum_update(checksum,data,header);g_checksum_update(checksum,data+payload,size);
    gsize digest_size=48;g_checksum_get_digest(checksum,digest,&digest_size);g_checksum_free(checksum);
    if(memcmp(expected,digest,48))pal_image_error("SHA-384 canonical digest mismatch");
    /* This CLI is explicitly Permissive. The source copy above is the only
     * content consumed; no later re-open can replace the verified payload. */
    s->pal_base=pal_align(DRAM_BASE+2*MiB,alignment);
    s->pal_size=1ULL<<(64-clz64(load-1));
    s->pal_info=DRAM_BASE+MiB;
    s->pal_data=pal_align(s->pal_base+s->pal_size,65536);
    uint64_t data_size=per_hart*machine->smp.cpus;
    s->pal_data_size=data_size?1ULL<<(64-clz64(MAX(data_size,65536ULL)-1)):0;
    uint64_t available=DRAM_BASE+machine->ram_size;
    if(s->pal_base>available || s->pal_size>available-s->pal_base ||
       s->pal_data>available || s->pal_data_size>available-s->pal_data)
        pal_image_error("PAL allocations do not fit DRAM");
    s->pal_reserve=MAX(16*MiB,pal_align(s->pal_data+s->pal_data_size-DRAM_BASE,65536));
    if(s->pal_reserve>=machine->ram_size)pal_image_error("no RAM left after retained PAL allocations");
    uint8_t *image=g_malloc0(s->pal_size);memcpy(image,data+payload,size);
    rom_add_blob_fixed("kotl-pal-code",image,s->pal_size,s->pal_base);g_free(image);
    if(s->pal_data_size) {
        uint8_t *scratch=g_malloc0(s->pal_data_size);
        rom_add_blob_fixed("kotl-pal-data",scratch,s->pal_data_size,s->pal_data);g_free(scratch);
    }
    uint8_t info[65536]={0};
    stl_le_p(info,0x10000);stl_le_p(info+4,0x100);
    stq_le_p(info+8,EV9_NATIVE_FEATURES|(1ULL<<33));
    stq_le_p(info+16,machine->smp.cpus);stq_le_p(info+24,s->pal_info+0x100);
    stq_le_p(info+32,s->pal_base);stq_le_p(info+40,s->pal_size);
    stq_le_p(info+48,s->pal_data_size?s->pal_data:0);stq_le_p(info+56,per_hart);
    stq_le_p(info+64,KAIA_BASE);stq_le_p(info+72,TIMER_BASE);stq_le_p(info+80,UART_BASE);
    stq_le_p(info+88,s->pal_info+0x200);stq_le_p(info+96,0x100); /* test ROM KSI entry */
    stq_le_p(info+112,DTB_BASE);
    for(unsigned i=0;i<machine->smp.cpus;i++)stq_le_p(info+0x100+i*8,i);
    stl_le_p(info+0x180,personality);stl_le_p(info+0x184,ldl_le_p(data+24));
    stq_le_p(info+0x188,ldq_le_p(data+16));stl_le_p(info+0x190,ppi);stl_le_p(info+0x194,flags);
    memcpy(info+0x198,expected,48);
    stq_le_p(info+0x200,2); /* count then {base,size,usage,reserved} records */
    stq_le_p(info+0x208,DRAM_BASE);stq_le_p(info+0x210,s->pal_reserve);stq_le_p(info+0x218,1);
    stq_le_p(info+0x228,DRAM_BASE+s->pal_reserve);stq_le_p(info+0x230,machine->ram_size-s->pal_reserve);
    rom_add_blob_fixed("kotl-pal-info",info,sizeof(info),s->pal_info);
    uint8_t boot[sizeof(kotl_pal_test_rom)];memcpy(boot,kotl_pal_test_rom,sizeof(boot));
    stq_le_p(boot+0x800,s->pal_base);stq_le_p(boot+0x808,s->pal_info);
    stq_le_p(boot+0x810,model==2 || (flags&16)?1:0);stq_le_p(boot+0x818,model);
    rom_add_blob_fixed("kotl-pal-test-rom",boot,sizeof(boot),0);
    s->entry=0;
    warn_report("Kotl PAL test boot uses Permissive policy; signatures are not authenticated");
}
static void reset_pal_test_pma(KotlState *s, AlphaCPU *cpu)
{
    if(!s->pal_image)return;
    CPUAlphaState *env=&cpu->env;
    env->ev9_pr[EV9_FPMA0+13]=s->pal_base|(64-clz64(s->pal_size-1))|
        EV9_PMA_VALID|EV9_PMA_F|EV9_PMA_R|EV9_PMA_X|EV9_PMA_CACHE;
    if(s->pal_data_size)env->ev9_pr[EV9_FPMA0+14]=s->pal_data|(64-clz64(s->pal_data_size-1))|
        EV9_PMA_VALID|EV9_PMA_F|EV9_PMA_R|EV9_PMA_W|EV9_PMA_CACHE|EV9_PMA_ATOMIC;
    env->ev9_pr[EV9_FPMA0+15]=s->pal_info|16|EV9_PMA_VALID|EV9_PMA_F|EV9_PMA_R|EV9_PMA_CACHE;
}
