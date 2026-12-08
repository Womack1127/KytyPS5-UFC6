import sys,re
L=open(sys.argv[1]).read().split('\n')
base0=set(); ptrs=set()
for l in L:
    s=l.strip()
    m=re.match(r'(%\w+) = OpAccessChain %_ptr_StorageBuffer__struct_15 %buffers %uint_0$',s)
    if m: base0.add(m.group(1))
for l in L:
    m=re.match(r'(%\w+) = OpAccessChain %_ptr_StorageBuffer_uint (%\w+) ',l.strip())
    if m and m.group(2) in base0: ptrs.add(m.group(1))
out=[];n=0
for l in L:
    m=re.match(r'(%\w+) = OpLoad (%\w+) (%\w+)(.*)$',l.strip())
    if m and m.group(3) in ptrs:
        r=m.group(1)
        out.append(f'{r}_raw = OpLoad {m.group(2)} {m.group(3)}{m.group(4)}')
        out.append(f'{r} = OpGroupNonUniformBroadcastFirst {m.group(2)} %uint_3 {r}_raw'); n+=1
        continue
    out.append(l)
open(sys.argv[2],'w').write('\n'.join(out)); print('uniform loads',n,file=sys.stderr)
