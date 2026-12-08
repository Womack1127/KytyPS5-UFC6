# nativeloop.py in.spvasm out.spvasm: upper-bound probe (valid only for wave-uniform loop counters):
# a loop exit of the form "ballot(!(i < n)) == active mask in both halves" branches on !(i < n)
# directly, as a native scalar branch would, so the driver can see the trip count.
import re, sys
lines = open(sys.argv[1]).read().split('\n')
n = 0
for k, line in enumerate(lines):
    m = re.match(r'\s*OpBranchConditional (%\w+) (%\w+) (%\w+)$', line)
    if not m: continue
    # the block: back to its label
    start = k
    while not re.match(r'\s*%\w+ = OpLabel$', lines[start]): start -= 1
    block = lines[start:k]
    nots = [re.match(r'\s*(%\w+) = OpLogicalNot %bool (%\w+)$', l) for l in block]
    nots = [x for x in nots if x]
    ballots = sum('OpGroupNonUniformBallot' in l for l in block)
    lt = [l for l in block if 'OpULessThan %bool' in l]
    if len(nots) == 1 and ballots == 4 and lt and len(block) < 30:
        lines[k] = line.replace(m.group(1), nots[0].group(1), 1); n += 1
open(sys.argv[2], 'w').write('\n'.join(lines)); print('loop exits made native:', n, file=sys.stderr)
