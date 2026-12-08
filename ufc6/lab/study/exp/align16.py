import sys,re
L=open(sys.argv[1]).read().split('\n'); out=[]; n=0
for l in L:
    m=re.match(r'\s*(%\w+) = OpShiftRightLogical %uint %81 %uint_2$',l)
    if m:
        out.append(f'{m.group(1)}_a = OpShiftRightLogical %uint %81 %uint_4'); out.append(f'{m.group(1)} = OpShiftLeftLogical %uint {m.group(1)}_a %uint_2'); n+=1
    else: out.append(l)
open(sys.argv[2],'w').write('\n'.join(out)); print('edits',n,file=sys.stderr)
