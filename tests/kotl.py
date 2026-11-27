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
    command = [a.qemu,'-M','kotl-ev9','-m','128M','-nographic','-nic','none','-bios',str(firmware),*extra]
    try:
        proc = subprocess.run(command,cwd=ROOT,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=20)
    except subprocess.TimeoutExpired as e:
        text = (e.stdout or b'').decode(errors='replace')
        (ROOT/'build'/f'kotl-{label}.log').write_text(text)
        raise AssertionError(f'{label}: timeout\n{text[:6000]}')
    text = proc.stdout.decode(errors='replace')
    (ROOT/'build'/f'kotl-{label}.log').write_text(text)
    assert proc.returncode == 0 and 'FAIL:' not in text and 'KOTL EV9 NATIVE TEST COMPLETE' in text, text
    print(f'{label}: PASS ({text.count("PASS:")} guest assertions)',flush=True)

nvme_image = ROOT/'build/kotl-nvme.img'
with nvme_image.open('wb') as f:
    f.truncate(16*1024*1024)

guest('native-single')
guest('native-smp8','-smp','8,sockets=1,cores=4,threads=2')
guest('native-pcie','-drive',f'if=none,id=d0,format=raw,file={nvme_image},snapshot=on',
      '-device','nvme,drive=d0,serial=KOTLTEST,addr=1','-device','qemu-xhci,id=xhci,addr=2',
      '-device','usb-kbd,bus=xhci.0')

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
        '-device','qemu-xhci,id=xhci,addr=2','-device','usb-kbd,bus=xhci.0']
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
        q.writeq(context+8*16,root|1);q.writeq(root,l2|1);q.writeq(l2,l1|1)
        q.writeq(l1+128*8,RAM|7)
        q.writeq(0x30000008,context);q.writeq(0x30000000,1);q.writeq(0x30000018,0)
        configure_nvme();submit_identify()
        poll(lambda:struct.unpack_from('<H',q.read(ACQ,16),14)[0]&1,'mapped NVMe completion timeout')
        completion=q.read(ACQ,16)
        check(struct.unpack_from('<H',completion,14)[0]>>1==0 and q.read(DATA+4,8).rstrip()==b'KOTLTEST',
              'NVMe Identify DMA succeeds through native IOMMU page tables')
        check(q.readq(l1+128*8)&96==96,'IOMMU updates accessed and dirty bits')
        q.writeq(l1+128*8,RAM|3);q.writeq(0x30000010,1);q.writeq(0x30000018,0)
        configure_nvme();submit_identify()
        poll(lambda:q.readq(0x30000018)>0,'read-only DMA mapping fault timeout')
        check(q.read(DATA,32)==bytes(32),'IOMMU write permission prevents device DMA writes')
        # QMP validates the generated tree and migration guard independently.
        sock=socket.socket(socket.AF_UNIX,socket.SOCK_STREAM);sock.connect(str(directory/'qmp'))
        stream=sock.makefile('rwb',buffering=0)
        def qmp(name,args=None):
            stream.write(json.dumps({'execute':name,'arguments':args or {}}).encode()+b'\n')
            while True:
                response=json.loads(stream.readline())
                if 'return' in response or 'error' in response:return response
        json.loads(stream.readline());qmp('qmp_capabilities')
        dtb=ROOT/'build/kotl-ev9.dtb'
        check('return' in qmp('dumpdtb',{'filename':str(dtb)}),'QMP exports generated devicetree')
        dts=subprocess.check_output(['dtc','-I','dtb','-O','dts',str(dtb)],stderr=subprocess.DEVNULL).decode()
        (ROOT/'build/kotl-ev9.dts').write_text(dts)
        check('cpu-map' in dts and 'iommu-map' in dts and '100000000' in dts,'DTB topology, DMA discovery and high memory')
        response=qmp('migrate',{'uri':'exec:cat > /dev/null'})
        check('error' in response and ('non-migratable' in str(response) or 'migration compatible' in str(response)),'unsupported migration rejected explicitly')
        check('return' in qmp('system_reset'),'QMP machine reset accepted')
        poll(lambda:q.readq(0x30000000)==0,'IOMMU reset timeout')
        check(q.readq(0x30000018)==0 and q.readq(0x03010200)==0 and q.readq(0x04000100)==0xffffffffffffffff,
              'reset clears IOMMU mappings, IRQ enables and timer state')
        qmp('quit');stream.close();sock.close()
    finally:
        if q:q.close()
        try:proc.wait(timeout=5)
        except subprocess.TimeoutExpired:proc.kill();proc.wait()
        log.close()

negative=subprocess.run([a.qemu,'-M','kotl-ev9','-m','128M','-display','none','-nic','none','-S','-only-migratable','-bios',str(firmware)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=10)
check(negative.returncode!=0 and b'kotl-ev9 draft device and native CPU state' in negative.stdout,'native machine migration blocker is installed')

print('KOTL EV9 INTEGRATION TESTS COMPLETE',flush=True)
