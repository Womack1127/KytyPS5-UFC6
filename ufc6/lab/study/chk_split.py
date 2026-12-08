import re,sys,collections
p=sys.argv[1]
L=open(p).read().split('\n')
defs={}; blocks=[]; cur=None; names={}
typ={}
for l in L:
    s=l.strip()
    m=re.match(r'(%\w+) = OpLabel',s)
    if m: cur={'id':m.group(1),'ins':[],'term':None,'merge':None}; blocks.append(cur); continue
    if cur is None:
        m=re.match(r'(%\w+) = (Op\w+) (.*)',s)
        if m: defs[m.group(1)]=(m.group(2),m.group(3).split(),'global')
        continue
    m=re.match(r'(%\w+) = (Op\w+) (.*)',s)
    if m: defs[m.group(1)]=(m.group(2),m.group(3).split(),cur['id']); cur['ins'].append((m.group(1),m.group(2),m.group(3)));continue
    m=re.match(r'(Op\w+)\s*(.*)',s)
    if m:
        op,rest=m.groups()
        if op in('OpBranch','OpBranchConditional','OpReturn','OpSwitch','OpKill','OpUnreachable'): cur['term']=(op,rest.split())
        elif op in('OpSelectionMerge','OpLoopMerge'): cur['merge']=(op,rest.split())
        else: cur['ins'].append((None,op,rest))
bid={b['id']:b for b in blocks}
# exchange variable: Workgroup pointer used by ballot-exchange: find OpVariable with Workgroup storage
wg=[k for k,v in defs.items() if v[0]=='OpVariable' and 'Workgroup' in v[1]]
print('workgroup vars',wg)
barrier_blocks=collections.Counter()
for b in blocks:
    for r,op,rest in b['ins']:
        if op=='OpControlBarrier': barrier_blocks[b['id']]+=1
print('blocks',len(blocks),'barriers',sum(barrier_blocks.values()),'barrier blocks',len(barrier_blocks))
# classify condition provenance
memo={}
def prov(v,depth=0):
    if v in memo: return memo[v]
    memo[v]=set()
    if v not in defs: return memo[v]
    op,args,blk=defs[v]
    s=set()
    if op=='OpGroupNonUniformBallot' and args[1]=='%uint_3': s.add('SGBALLOT')
    elif op in('OpGroupNonUniformAll','OpGroupNonUniformAny','OpGroupNonUniformAllEqual','OpGroupNonUniformBroadcastFirst','OpGroupNonUniformShuffle','OpGroupNonUniformBroadcast'): s.add('SGVOTE')
    elif op=='OpLoad':
        root=args[1]
        while root in defs and defs[root][0] in('OpAccessChain','OpInBoundsAccessChain'): root=defs[root][1][1]
        if root in wg: s.add('XCHG')
        else: s.add('VAR')
    elif op=='OpPhi':
        s.add('PHI')
        for a in args[1::2]:
            if a.startswith('%'): s|=prov(a)
    else:
        for a in args[1:]:
            if a.startswith('%'): s|=prov(a)
    memo[v]=s; return s
succ=lambda b: [] if not b['term'] else [x for x in b['term'][1] if x.startswith('%')] if b['term'][0]=='OpBranch' else b['term'][1][1:3] if b['term'][0]=='OpBranchConditional' else []
loc=whole=0; bad=[]
def region(b):
    # blocks between branch and its merge (structured)
    m=b['merge'][1][0]; seen=set(); st=list(succ(b)); 
    while st:
        x=st.pop()
        if x==m or x in seen or x not in bid: continue
        seen.add(x); st+=succ(bid[x])
    return seen
for b in blocks:
    if b['term'] and b['term'][0]=='OpBranchConditional':
        c=b['term'][1][0]; pr=prov(c)
        kind='whole' if 'XCHG' in pr and not pr&{'SGBALLOT','SGVOTE'} else ('local' if pr&{'SGBALLOT','SGVOTE'} else 'other:'+','.join(sorted(pr)))
        if kind=='local': loc+=1
        elif kind=='whole': whole+=1
        if b['merge'] and kind!='whole':
            reg=region(b); nb=sum(barrier_blocks[x] for x in reg)
            if nb: bad.append((b['id'],kind,sorted(pr),nb))
print('cond branches local',loc,'whole(xchg)',whole)
print('NON-WHOLE branches that control barriers:',len(bad)); [print(' ',x) for x in bad[:20]]




