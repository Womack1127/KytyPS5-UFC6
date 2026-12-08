import re,sys
def load(p):
    d={};st=None
    for l in open(p,errors='replace'):
        m=re.search(r'Register Count=(\d+) Binary Size=(\d+).*Local Memory Size=(\d+)',l)
        if m: st=(int(m.group(1)),int(m.group(2)),int(m.group(3))-68719476736);continue
        m=re.match(r'^(\d+)\s+([0-9a-f]{16}) cs\s',l)
        if m: d[m.group(2)]=st; st=None
    return d
def occ(r): return min(48,65536//(((r+7)//8)*8*32))
if __name__=='__main__':
    a=load(sys.argv[1]);b=load(sys.argv[2])
    c=[h for h in a if h in b and a[h] and b[h]]
    tb=sum(a[h][1] for h in c);ta=sum(b[h][1] for h in c)
    print('common',len(c),'code %+.2f%%'%((ta-tb)*100/tb),'regs fewer',sum(b[h][0]<a[h][0] for h in c),'more',sum(b[h][0]>a[h][0] for h in c),'occ up',sum(occ(b[h][0])>occ(a[h][0]) for h in c),'down',sum(occ(b[h][0])<occ(a[h][0]) for h in c),'spills',sum(1 for h in b if b[h] and b[h][2]))
    for p in ['0df40019','0e9d8b7f','5a05e4de','37eda09a','2ef93a49','5429ea1e','c45d30e2','11699e14']:
        for h in b:
            if h.startswith(p): print(p,'regs',a.get(h,[None])[0] and a[h][0],'->',b[h][0],'bin',a.get(h) and a[h][1],'->',b[h][1])
