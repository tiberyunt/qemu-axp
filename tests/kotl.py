#!/usr/bin/env python3
"""Kotl EV9 native guest and qtest integration checks (no external Python packages)."""
import argparse
import json
import os
import socket
import struct
import subprocess
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--qemu', default=str(ROOT/'build/qemu-kotl/qemu-system-alpha'))
a = p.parse_args()
firmware = ROOT/'build/kotl-payload/native-test.bin'

def guest(label, *extra):
    command = [a.qemu,'-M','kotl-ev9,part=z1-lite','-m','128M','-smp','1','-nographic','-nic','none','-bios',str(firmware),*extra]
    try:
        proc = subprocess.run(command,cwd=ROOT,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=20)
    except subprocess.TimeoutExpired as e:
        text = (e.stdout or b'').decode(errors='replace')
        (ROOT/'build'/f'kotl-{label}.log').write_text(text)
        raise AssertionError(f'{label}: timeout\n{text[:6000]}')
    text = proc.stdout.decode(errors='replace')
    (ROOT/'build'/f'kotl-{label}.log').write_text(text)
    assert proc.returncode == 0 and 'FAIL:' not in text and 'KOTL EV9 ARCHITECTURE TEST COMPLETE' in text, text
    print(f'{label}: PASS ({text.count("PASS:")} guest assertions)',flush=True)

nvme_image = ROOT/'build/kotl-nvme.img'
with nvme_image.open('wb') as f:
    f.truncate(16*1024*1024)

guest('native-single')
guest('native-smp8','-smp','8,sockets=1,cores=4,threads=2')
guest('native-pcie','-drive',f'if=none,id=d0,format=raw,file={nvme_image},snapshot=on',
      '-device','nvme,drive=d0,serial=KOTLTEST,addr=1','-device','qemu-xhci,id=xhci,addr=2',
      '-device','usb-kbd,bus=xhci.0','-device','edu,addr=3')

class QTest:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX,socket.SOCK_STREAM)
        deadline = time.monotonic()+10
        while True:
            try:
                self.socket.connect(str(path));break
            except (FileNotFoundError,ConnectionRefusedError):
                if time.monotonic()>deadline:raise
                time.sleep(0.01)
        self.socket.settimeout(10)
        self.stream = self.socket.makefile('rwb',buffering=0)
    def command(self, command):
        self.socket.sendall(command.encode()+b'\n')
        while True:
            line=self.stream.readline().decode().strip()
            if line.startswith('IRQ '):continue
            assert line.startswith('OK'), (command,line)
            return line[2:].strip()
    def readq(self, addr):return int(self.command(f'readq {addr:#x}'),0)
    def readl(self, addr):return int(self.command(f'readl {addr:#x}'),0)
    def writeq(self, addr,value):self.command(f'writeq {addr:#x} {value:#x}')
    def writel(self, addr,value):self.command(f'writel {addr:#x} {value:#x}')
    def writew(self, addr,value):self.command(f'writew {addr:#x} {value:#x}')
    def writeb(self, addr,value):self.command(f'writeb {addr:#x} {value:#x}')
    def write(self, addr,data):self.command(f'write {addr:#x} {len(data):#x} 0x{data.hex()}')
    def read(self, addr,count):return bytes.fromhex(self.command(f'read {addr:#x} {count:#x}')[2:])
    def close(self):self.stream.close();self.socket.close()

def check(ok, message):
    assert ok,message
    print('qtest: PASS: '+message,flush=True)

RAM=0x100000000
with tempfile.TemporaryDirectory(prefix='kotl-',dir='/tmp') as directory:
    directory=Path(directory)
    command=[a.qemu,'-M','kotl-ev9','-m','128M','-smp','2','-S','-display','none','-serial','null',
        '-monitor','none','-nic','none','-bios',str(firmware),
        '-qtest',f'unix:{directory}/qtest,server=on,wait=off',
        '-qmp',f'unix:{directory}/qmp,server=on,wait=off',
        '-drive',f'if=none,id=d0,format=raw,file={nvme_image},snapshot=on',
        '-device','nvme,drive=d0,serial=KOTLTEST,addr=1',
        '-device','qemu-xhci,id=xhci,addr=2','-device','usb-kbd,bus=xhci.0',
        '-device','edu,addr=3']
    log=(ROOT/'build/kotl-qtest.log').open('wb')
    proc=subprocess.Popen(command,cwd=ROOT,stdout=log,stderr=subprocess.STDOUT)
    q=None
    try:
        q=QTest(directory/'qtest')
        check(q.readq(0x02000000)==0x4b4f544c455639,'system controller identity')
        check(q.readq(0x02000028)==RAM and q.readq(0x02000030)==128*1024*1024,'normative high DRAM map')
        q.writeq(RAM+0x1000,0x123456789abcdef0)
        check(q.readq(RAM+0x1000)==0x123456789abcdef0,'physical RAM reads and writes')
        q.writeq(0x03010200,(1<<60)|(1<<61))
        q.writel(0x03001000+60*4,9)
        q.writel(0x03001000+61*4,3)
        q.writel(0x03010040,61);q.writel(0x03010040,60)
        check(q.readl(0x03010000)==60 and q.readl(0x03010000)==61 and q.readl(0x03010000)==0,
              'KAIA priorities and interrupt-file claim')
        q.writel(0x03010204,0xffffffff)
        check(q.readq(0x03010200)==(1<<60)|(1<<61),'KAIA bitmap rejects half-width writes')
        q.writel(0x03000004,1)
        q.writeq(0x03011200,2)
        q.writeb(0x10000001,2)
        check(q.readq(0x03011100)&2,'UART wired interrupt routed to hart 1')
        q.writeb(0x10000001,0)
        check(not(q.readq(0x03011100)&2),'UART interrupt deassertion')
        check(q.readq(0x04000008)==24000000,'KTIMER frequency')
        check(q.readl(0x40008000)!=0xffffffff,'NVMe on PCIe ECAM')
        check(q.readl(0x40010008)>>8==0x0c0330,'xHCI on PCIe ECAM')
        q.writel(0x40010010,4);q.writel(0x40010014,0x100)
        q.writew(0x40010004,2)
        check(q.readl(0x10000000000)&255==0x40,'xHCI 64-bit BAR above 1 TiB')
        # NVMe BAR and polled admin queue. Commands use the real PCI DMA path.
        BAR=0x80000000
        q.writel(0x40008010,BAR);q.writel(0x40008014,0);q.writew(0x40008004,6)
        ASQ=RAM+0x100000;ACQ=RAM+0x104000;DATA=RAM+0x108000
        def configure_nvme():
            q.writel(BAR+0x14,0)
            q.write(ASQ,bytes(0x4000));q.write(ACQ,bytes(0x4000));q.write(DATA,bytes(4096))
            q.writel(BAR+0x24,15|(15<<16));q.writeq(BAR+0x28,ASQ);q.writeq(BAR+0x30,ACQ)
            q.writel(BAR+0x14,1|(6<<16)|(4<<20))
            deadline=time.monotonic()+5
            while not(q.readl(BAR+0x1c)&1):
                assert time.monotonic()<deadline,'NVMe controller readiness timeout'
        def submit_identify():
            cmd=bytearray(64)
            struct.pack_into('<I',cmd,0,6|(1<<16))
            struct.pack_into('<Q',cmd,24,DATA)
            struct.pack_into('<I',cmd,40,1)
            q.write(ASQ,cmd);q.writel(BAR+0x1000,1)
        def poll(predicate, message):
            deadline=time.monotonic()+5
            while not predicate():
                assert time.monotonic()<deadline,message
                time.sleep(0.005)
        configure_nvme();submit_identify()
        poll(lambda:q.readq(0x30000018)>0,'default-deny DMA fault timeout')
        check(q.readq(0x30000028)>>16==8 and q.read(DATA,32)==bytes(32),
              'IOMMU denies unmapped NVMe DMA and records requester ID')
        context=RAM+0x200000;root=RAM+0x300000;l2=RAM+0x304000;l1=RAM+0x308000
        for address in (context,root,l2,l1):q.write(address,bytes(0x4000))
        q.writeq(context+8*32,root|1);q.writeq(root,l1|1)
        q.writeq(l1+128*8,RAM|7)
        q.writeq(0x30000008,context);q.writeq(0x30000000,1);q.writeq(0x30000018,0)
        configure_nvme();submit_identify()
        poll(lambda:struct.unpack_from('<H',q.read(ACQ,16),14)[0]&1,'mapped NVMe completion timeout')
        completion=q.read(ACQ,16)
        check(struct.unpack_from('<H',completion,14)[0]>>1==0 and q.read(DATA+4,8).rstrip()==b'KOTLTEST',
              'NVMe Identify DMA succeeds through native IOMMU page tables')
        check(q.readq(l1+128*8)&192==192,'IOMMU updates accessed and dirty bits')
        q.writeq(l1+128*8,RAM|3);q.writeq(0x30000010,1);q.writeq(0x30000018,0)
        configure_nvme();submit_identify()
        poll(lambda:q.readq(0x30000018)>0,'read-only DMA mapping fault timeout')
        check(q.read(DATA,32)==bytes(32),'IOMMU write permission prevents device DMA writes')
        # Three native formats plus explicit legacy; every format uses real DMA.
        for granule,legacy in ((4096,False),(8192,False),(16384,False),(8192,True)):
            lower=RAM+0x30c000
            for table in (root,l2,l1,lower):q.write(table,bytes(0x4000))
            selector={16384:0,4096:1,8192:2}[granule]
            q.writeq(context+8*32,root|1|(selector<<1)|(8 if legacy else 0))
            if legacy:
                def old_pte(address,flags):return ((address>>13)<<32)|flags
                q.writeq(root,old_pte(l2,0x101));q.writeq(l2+512*8,old_pte(l1,0x101))
                for address in (ASQ,ACQ,DATA):q.writeq(l1+((address>>13)&1023)*8,old_pte(address,0x1101))
            elif granule==4096:
                q.writeq(root,l2|1);q.writeq(l2+4*8,l1|1);q.writeq(l1,lower|1)
                for address in (ASQ,ACQ,DATA):q.writeq(lower+((address>>12)&511)*8,address|7)
            elif granule==8192:
                q.writeq(root,l2|1);q.writeq(l2,l1|1);q.writeq(l1+512*8,lower|1)
                for address in (ASQ,ACQ,DATA):q.writeq(lower+((address>>13)&1023)*8,address|7)
            else:
                q.writeq(root,l2|1);q.writeq(l2+128*8,l1|1)
                for address in (ASQ,ACQ,DATA):q.writeq(l1+((address>>14)&2047)*8,address|7)
            q.writeq(0x30000010,1);q.writeq(0x30000018,0)
            configure_nvme();submit_identify()
            poll(lambda:struct.unpack_from('<H',q.read(ACQ,16),14)[0]&1,'granule DMA timeout')
            check(q.readq(0x30000018)==0 and q.read(DATA+4,8).rstrip()==b'KOTLTEST',
                  f'NVMe DMA through {granule}-byte '+('legacy' if legacy else 'native')+' IOMMU domain')
            if legacy:
                check(q.readq(l1+((DATA>>13)&1023)*8)&0x60000==0,'legacy PTE software bits are preserved')
        # Real MSI-X writes must be remapped by requester, never ordinary MMIO DMA.
        CONFIG=0x40008000
        cap=q.readl(CONFIG+0x34)&255
        while cap and (q.readl(CONFIG+cap)&255)!=0x11:
            cap=(q.readl(CONFIG+cap)>>8)&255
        check(bool(cap),'NVMe advertises MSI-X on EV9')
        table_info=q.readl(CONFIG+cap+4);bir=table_info&7
        MSIXBAR=0x81000000
        if bir:
            q.writel(CONFIG+0x10+bir*4,MSIXBAR)
            q.writel(CONFIG+0x14+bir*4,0)
        else:MSIXBAR=BAR
        MSIX=MSIXBAR+(table_info&~7)
        q.writeq(MSIX,0x03f00000);q.writel(MSIX+8,7);q.writel(MSIX+12,0)
        q.writew(CONFIG+cap+2,0x8000)
        FQ=RAM+0x400000;IQ=RAM+0x404000;REMAP=RAM+0x408000
        q.write(FQ,bytes(4096));q.write(IQ,bytes(4096));q.write(REMAP,bytes(4096))
        check(q.readq(0x30000090)==7,'IOMMU advertises queues and interrupt remapping')
        q.writeq(0x30000030,0x03000000);q.writeq(0x30000038,3)
        check(q.readq(0x30000030)==0 and q.readq(0x30000038)==0,'fault queue rejects MMIO backing and invalid capacity')
        q.writeq(0x30000030,FQ);q.writeq(0x30000038,2)
        q.writeq(0x30000030,FQ+128)
        check(q.readq(0x30000030)==FQ,'active fault queue backing cannot be changed')
        q.writeq(0x30000018,0)
        for attempt in range(3):
            configure_nvme();submit_identify()
            poll(lambda:struct.unpack_from('<H',q.read(ACQ,16),14)[0]&1,'MSI-X completion timeout')
        poll(lambda:q.readq(0x30000050)>0,'fault ring overflow timeout')
        check(q.readq(0x30000040)==2 and q.readq(0x30000050)>=1,
              'fault queue preserves records and reports overflow')
        address,info,sequence,reserved=struct.unpack('<QQQQ',q.read(FQ,32))
        check(address==0x03f00000 and info>>16==8 and info&8 and sequence and not reserved,
              'denied MSI-X records requester and interrupt fault')
        q.writeq(0x03010200,1<<4)
        q.writeq(0x30000018,0)
        check(q.readl(0x03010000)==4 and q.readl(0x03010000)==4,
              'queued faults keep a level IRQ after legacy counter acknowledgement')
        q.writel(0x03010048,4)
        check(q.readl(0x03010000)==4,'software pending clear cannot hide an asserted fault level')
        q.writeq(0x30000048,q.readq(0x30000040)+1)
        check(q.readq(0x30000048)==0,'fault consumer cannot advance beyond the producer')
        q.writel(0x03000010,1);q.writeq(0x03011200,(1<<4)|2)
        check(q.readl(0x03011000)==4 and q.readl(0x03010000)==0,'fault level follows KAIA routing')
        q.writel(0x03000010,0);q.writeq(0x03011200,2)
        q.writeq(0x30000048,q.readq(0x30000040));q.writeq(0x30000050,0)
        check(q.readl(0x03010000)==0,'draining faults and overflow releases IRQ')
        # Grant vector 7 only to hart 1, source 64 for requester 8.
        q.writeq(context+8*32+16,REMAP|1);q.writeq(REMAP+7*8,1|(1<<4)|(64<<16))
        q.writeq(0x03011208,1)
        configure_nvme();submit_identify()
        poll(lambda:q.readq(0x03011108)&1,'remapped MSI-X timeout')
        check(q.readl(0x03011000)==64 and q.readl(0x03011000)==0 and
              q.readl(0x03010000)==0,'NVMe MSI-X reaches only remapped hart and source')
        q.writel(MSIX+12,1)
        configure_nvme();submit_identify()
        poll(lambda:struct.unpack_from('<H',q.read(ACQ,16),14)[0]&1,'masked MSI-X completion timeout')
        check(not(q.readq(0x03011108)&1),'MSI-X vector mask defers delivery')
        q.writel(MSIX+12,0)
        poll(lambda:q.readq(0x03011108)&1,'MSI-X unmask timeout')
        check(q.readl(0x03011000)==64,'MSI-X unmask delivers pending vector')
        # A different requester cannot borrow the NVMe remapping context.
        q.writeq(context+8*32+16,0);q.writeq(context+16*32+16,REMAP|1)
        configure_nvme();submit_identify()
        poll(lambda:q.readq(0x30000040)>q.readq(0x30000048),'requester isolation timeout')
        check(not(q.readq(0x03011108)&1),'MSI-X cannot use another requester remap table')
        q.writeq(context+8*32+16,REMAP|1)
        # The standard PCI EDU endpoint exercises MSI, separate from NVMe MSI-X.
        def drain_faults():
            q.writeq(0x30000018,0);q.writeq(0x30000048,q.readq(0x30000040));q.writeq(0x30000050,0)
        drain_faults()
        EDUCFG=0x40018000;EDUBAR=0x82000000;REMAP2=REMAP+4096
        q.write(REMAP2,bytes(4096));q.writeq(context+24*32,root|13)
        q.writeq(context+24*32+16,REMAP2|1);q.writeq(REMAP2+9*8,1|(65<<16))
        q.writel(EDUCFG+0x10,EDUBAR);q.writew(EDUCFG+4,6)
        msi=q.readl(EDUCFG+0x34)&255
        while msi and (q.readl(EDUCFG+msi)&255)!=5:msi=(q.readl(EDUCFG+msi)>>8)&255
        check(bool(msi),'PCI endpoint advertises MSI on EV9')
        flags=(q.readl(EDUCFG+msi)>>16)&65535
        check(bool(flags&128),'MSI endpoint supports a 64-bit message address')
        q.writel(EDUCFG+msi+4,0x03f00000);q.writel(EDUCFG+msi+8,0)
        q.writew(EDUCFG+msi+12,9);q.writew(EDUCFG+msi+2,flags|1)
        q.writeq(0x03010208,2)
        q.writel(EDUBAR+0x60,1)
        poll(lambda:q.readq(0x03010108)&2,'MSI delivery timeout')
        check(q.readl(0x03010000)==65 and not(q.readq(0x03011108)&1),
              'MSI uses its own requester table and destination')
        q.writel(EDUBAR+0x64,1)
        for bad in (1|(7<<4)|(65<<16),1|(3<<16),1|(65<<16)|256):
            q.writeq(REMAP2+9*8,bad);q.writel(EDUBAR+0x60,1)
            poll(lambda:q.readq(0x30000018)>0,'invalid MSI remap fault timeout')
            check(not(q.readq(0x03010108)&2),'invalid remap hart/source/reserved bits rejected')
            drain_faults();q.writel(EDUBAR+0x64,1)
        q.writeq(REMAP2+9*8,1|(65<<16))
        q.writew(EDUCFG+msi+12,256);q.writel(EDUBAR+0x60,1)
        poll(lambda:q.readq(0x30000018)>0,'invalid MSI vector timeout')
        check(not(q.readq(0x03010108)&2),'out-of-range MSI payload cannot select an interrupt')
        drain_faults();q.writel(EDUBAR+0x64,1);q.writew(EDUCFG+msi+12,9)
        for address in (0x03f00008,0x03010040):
            q.writel(EDUCFG+msi+4,address);q.writel(EDUBAR+0x60,1)
            poll(lambda:q.readq(0x30000018)>0,'invalid MSI address timeout')
            check(not(q.readq(0x03010108)&2),'MSI cannot write arbitrary KAIA registers or doorbell offsets')
            drain_faults();q.writel(EDUBAR+0x64,1)
        q.writel(EDUCFG+msi+4,0x03f00000)
        # Invalidation and fence descriptors complete in submission order.
        q.writeq(0x30000060,IQ+1);q.writeq(0x30000068,3)
        check(q.readq(0x30000068)==0 and q.readq(0x30000080)==1,'invalidation queue rejects malformed configuration')
        q.writeq(0x30000068,0)
        q.writeq(0x30000060,IQ);q.writeq(0x30000068,4)
        q.write(IQ,struct.pack('<QQQQ',1,0,0,101)+struct.pack('<QQQQ',2|(8<<16),0,0,102)+
                      struct.pack('<QQQQ',3,0,0,103))
        q.writeq(0x30000078,3)
        check(q.readq(0x30000070)==3 and q.readq(0x30000088)==103 and not q.readq(0x30000080),
              'global/requester invalidation and fence completion ordering')
        q.writeq(IQ+3*32,255);q.writeq(0x30000078,4)
        check(q.readq(0x30000070)==3 and q.readq(0x30000080)==2,
              'malformed invalidation stops without false completion')
        q.write(IQ+3*32,struct.pack('<QQQQ',3,0,0,104));q.writeq(0x30000078,4)
        check(q.readq(0x30000070)==4 and q.readq(0x30000088)==104,
              'corrected descriptor can resume invalidation queue')
        q.writeq(0x30000078,9)
        check(q.readq(0x30000080)==4 and q.readq(0x30000070)==4,
              'invalidation queue rejects producer overrun')
        # QMP validates the generated tree and migration guard independently.
        sock=socket.socket(socket.AF_UNIX,socket.SOCK_STREAM);sock.connect(str(directory/'qmp'))
        stream=sock.makefile('rwb',buffering=0)
        def qmp(name,args=None):
            stream.write(json.dumps({'execute':name,'arguments':args or {}}).encode()+b'\n')
            while True:
                response=json.loads(stream.readline())
                if 'return' in response or 'error' in response:return response
        json.loads(stream.readline());qmp('qmp_capabilities')
        check('error' in qmp('qom-set',{'path':'/machine','property':'model','value':'pal'}), 'boot model request cannot change after machine creation')
        dtb=ROOT/'build/kotl-ev9.dtb'
        check('return' in qmp('dumpdtb',{'filename':str(dtb)}),'QMP exports generated devicetree')
        dts=subprocess.check_output(['dtc','-I','dtb','-O','dts',str(dtb)],stderr=subprocess.DEVNULL).decode()
        (ROOT/'build/kotl-ev9.dts').write_text(dts)
        check('kotl,native-table-levels' in dts and 'interrupts-extended' in dts and 'cpu-map' in dts and 'iommu-map' in dts and '100000000' in dts,'DTB topology, DMA discovery and high memory')
        check('msi-map' in dts and 'msi-controller' in dts and 'kotl,msi-doorbell' in dts,'DTB discovers requester MSI remapping and doorbell')
        response=qmp('migrate',{'uri':'exec:cat > /dev/null'})
        check('error' in response and ('non-migratable' in str(response) or 'migration compatible' in str(response)),'unsupported migration rejected explicitly')
        check('return' in qmp('system_reset'),'QMP machine reset accepted')
        poll(lambda:q.readq(0x30000000)==0,'IOMMU reset timeout')
        check(q.readq(0x30000018)==0 and q.readq(0x03010200)==0 and q.readq(0x04000100)==0xffffffffffffffff,
              'reset clears IOMMU mappings, IRQ enables and timer state')
        check(all(q.readq(0x30000000+offset)==0 for offset in (0x30,0x38,0x40,0x48,0x50,0x60,0x68,0x70,0x78,0x80,0x88)),
              'reset clears fault and invalidation queues')
        qmp('quit');stream.close();sock.close()
    finally:
        if q:q.close()
        try:proc.wait(timeout=5)
        except subprocess.TimeoutExpired:proc.kill();proc.wait()
        log.close()

negative=subprocess.run([a.qemu,'-M','kotl-ev9','-m','128M','-display','none','-nic','none','-S','-only-migratable','-bios',str(firmware)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=10)
check(negative.returncode!=0 and b'kotl-ev9 draft device and native CPU state' in negative.stdout,'native machine migration blocker is installed')

print('KOTL EV9 INTEGRATION TESTS COMPLETE',flush=True)
