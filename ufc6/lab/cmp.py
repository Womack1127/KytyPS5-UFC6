import re,sys
def load(p):
    out=[];stats=None
    for l in open(p,errors='replace'):
        m=re.search(r'Register Count=(\d+) Binary Size=(\d+).*Local Memory Size=(\d+)',l)
        if m: stats=(int(m.group(1)),int(m.group(2)),int(m.group(3))-68719476736); continue
        m=re.match(r'^(\d+)\s+([0-9a-f]{16}) cs\s+\d+\s+\S+\s+\S+\s+\S+\s+(\d+)',l)
        if m: out.append([m.group(1),m.group(2)[:8],int(m.group(3)),stats,re.findall(r'b\d+\S*',l)]); stats=None
    return out
a=load(sys.argv[1]);b=load(sys.argv[2])
for x,y in zip(a,b):
    if not x[3] or not y[3]: print(x[0],x[1],'no stats'); continue
    print(f"{x[0]:>5} {x[1]}  spv {x[2]:6d}->{y[2]:6d}  regs {x[3][0]:3d}->{y[3][0]:3d}  bin {x[3][1]:7d}->{y[3][1]:7d} ({(y[3][1]-x[3][1])*100/x[3][1]:+.1f}%)  spill {x[3][2]}->{y[3][2]}")
