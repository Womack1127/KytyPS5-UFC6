import sys,re
L=open(sys.argv[1]).read().split('\n')
conds=set()
for l in L:
    m=re.match(r'\s*(%\w+) = OpULessThan %bool (%\w+) %uint_536870848$',l.strip())
    if m: conds.add(m.group(1))
out=[];n=0
for l in L:
    s=l.strip()
    m=re.match(r'(%\w+) = OpSelect (%\w+) (%\w+) (%\w+) %\w+$',s)
    if m and m.group(3) in conds:
        l=f'{m.group(1)} = OpCopyObject {m.group(2)} {m.group(4)}'; n+=1
    m=re.match(r'(%\w+) = OpExtInst %uint %\w+ UMin (%\w+) %uint_536870848$',s)
    if m:
        l=f'{m.group(1)} = OpCopyObject %uint {m.group(2)}'; n+=1
    out.append(l)
open(sys.argv[2],'w').write('\n'.join(out)); print('edits',n,file=sys.stderr)
