import re,sys,subprocess
out=subprocess.run([sys.executable,'-I','cmp.py',sys.argv[1],sys.argv[2]],capture_output=True,text=True).stdout
def occ(r): return min(48,65536//(((r+7)//8)*8*32))
fewer=more=sm=lg=up=dn=0;tb=ta=0;hot={}
for l in out.splitlines():
    m=re.search(r'(\w{8})\s+spv\s+\d+->\s*\d+\s+regs\s+(\d+)->\s*(\d+)\s+bin\s+(\d+)->\s*(\d+)',l)
    if not m: continue
    h,r0,r1,b0,b1=m.group(1),*map(int,m.groups()[1:])
    tb+=b0;ta+=b1;fewer+=r1<r0;more+=r1>r0;sm+=b1<b0;lg+=b1>b0;up+=occ(r1)>occ(r0);dn+=occ(r1)<occ(r0)
    hot.setdefault(h,(r0,r1,b0,b1))
print(sys.argv[1],'->',sys.argv[2],': regs fewer',fewer,'more',more,'| code smaller',sm,'larger',lg,'total %+.2f%%'%((ta-tb)*100/tb),'| occupancy up',up,'down',dn)
for h in ['0df40019','0e9d8b7f','5a05e4de','37eda09a','2ef93a49','c45d30e2','11699e14','5429ea1e']:
    r0,r1,b0,b1=hot[h]; print(f'  {h} regs {r0}->{r1} code {(b1-b0)*100/b0:+.1f}%')
