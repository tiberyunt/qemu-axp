#!/usr/bin/env python3
"""Execute real F/PAL/K/U tests against every supported CPU table format."""
from pathlib import Path
import subprocess
ROOT=Path(__file__).resolve().parent.parent
for name,granule,full in [('native-4k',12,0),('native-8k',13,0),('native-16k',14,0),('legacy-full-pal',13,1),('z1-16-native-4k',12,0)]:
 out=ROOT/'build/architecture'/name;out.mkdir(parents=True,exist_ok=True)
 with (out/'build.log').open('wb') as log:
  subprocess.run(['make','-C',str(ROOT/'qemu/payload'),f'OUT={out}',f'GRANULE={granule}',f'FULL={full}'],stdout=log,stderr=subprocess.STDOUT,check=True)
 command=[str(ROOT/'build/qemu-kotl/qemu-system-alpha'),'-M','kotl-ev9','-m','128M','-display','none','-serial','stdio','-monitor','none','-nic','none','-bios',str(out/'native-test.bin')]
 if name.startswith('z1-16'):
  command[2]='kotl-ev9,part=z1'
  command.extend(['-smp','16,sockets=1,cores=16,threads=1'])
 try:result=subprocess.run(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=12)
 except subprocess.TimeoutExpired as e:
  (out/'serial.log').write_bytes(e.stdout or b'');raise
 (out/'serial.log').write_bytes(result.stdout)
 text=result.stdout.decode(errors='replace')
 assert result.returncode==0 and 'FAIL:' not in text and 'KOTL EV9 ARCHITECTURE TEST COMPLETE' in text,(name,text)
 print(name+': PASS ('+str(text.count('PASS:'))+' architectural checks)',flush=True)

for name, machine, topology in [
 ('21564-smt', 'kotl-ev9,part=21564', '8,sockets=1,cores=4,threads=2'),
 ('21564-core-limit', 'kotl-ev9,part=21564', '8,sockets=1,cores=8,threads=1'),
 ('z1-smt', 'kotl-ev9,part=z1', '16,sockets=1,cores=8,threads=2'),
 ('lite-core-limit', 'kotl-ev9,part=z1-lite', '8,sockets=1,cores=8,threads=1'),
]:
 result=subprocess.run([str(ROOT/'build/qemu-kotl/qemu-system-alpha'),'-M',machine,'-smp',topology,
                        '-m','128M','-display','none','-serial','none','-monitor','none','-nic','none'],
                       stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=5)
 assert result.returncode!=0 and b'topology' in result.stdout,(name,result.stdout)
 print(name+': PASS (illegal topology rejected)',flush=True)
