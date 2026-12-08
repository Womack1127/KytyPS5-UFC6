# spvpretty.py <in.spvasm> <out.txt>: readable pseudo-code of a Kyty-translated compute shader.
# Folds the guarded storage load idiom into B<k>[idx], drops bitcasts, inlines single-use values.
import re, sys

src = open(sys.argv[1], encoding="utf-8").read().splitlines()
insts = []
for line in src:
    line = line.strip()
    if not line or line.startswith(";"):
        continue
    m = re.match(r"(%\w+) = (Op\w+)\s*(.*)", line)
    if m:
        insts.append((m.group(1), m.group(2), m.group(3).split()))
    else:
        parts = line.split()
        insts.append((None, parts[0], parts[1:]))

const, defs, uses = {}, {}, {}
for rid, op, a in insts:
    if op == "OpConstant":
        const[rid] = a[1]
    elif op == "OpConstantTrue":
        const[rid] = "true"
    elif op == "OpConstantFalse":
        const[rid] = "false"
    if rid:
        defs[rid] = (op, a)
for rid, op, a in insts:
    for x in a:
        if x.startswith("%"):
            uses[x] = uses.get(x, 0) + 1
phiargs = set()
for rid, op, a in insts:
    if op == "OpPhi":
        phiargs.update(x for x in a[1:] if x.startswith("%"))

BIN = {"OpIAdd": "+", "OpISub": "-", "OpIMul": "*", "OpUDiv": "/", "OpUMod": "%",
       "OpFAdd": "+.", "OpFSub": "-.", "OpFMul": "*.", "OpFDiv": "/.",
       "OpShiftRightLogical": ">>", "OpShiftRightArithmetic": ">>s", "OpShiftLeftLogical": "<<",
       "OpBitwiseAnd": "&", "OpBitwiseOr": "|", "OpBitwiseXor": "^",
       "OpLogicalAnd": "&&", "OpLogicalOr": "||", "OpIEqual": "==", "OpINotEqual": "!=",
       "OpULessThan": "<u", "OpULessThanEqual": "<=u", "OpUGreaterThan": ">u",
       "OpUGreaterThanEqual": ">=u", "OpSLessThan": "<s", "OpSGreaterThanEqual": ">=s",
       "OpSLessThanEqual": "<=s", "OpSGreaterThan": ">s",
       "OpFOrdLessThan": "<o", "OpFOrdGreaterThan": ">o", "OpFOrdLessThanEqual": "<=o",
       "OpFOrdGreaterThanEqual": ">=o", "OpFUnordLessThan": "<un", "OpFUnordGreaterThan": ">un",
       "OpFOrdEqual": "==o", "OpFUnordNotEqual": "!=un", "OpFOrdNotEqual": "!=o",
       "OpLogicalEqual": "==", "OpLogicalNotEqual": "!="}
SKIP = {"OpCapability", "OpExtension", "OpExtInstImport", "OpMemoryModel", "OpEntryPoint",
        "OpExecutionMode", "OpName", "OpMemberName", "OpDecorate", "OpMemberDecorate",
        "OpFunction", "OpFunctionEnd", "OpSource"}

expr = {}
out = []
NOINLINE = {"OpPhi", "OpImageFetch", "OpImageDrefGather", "OpImageGather", "OpImageSampleExplicitLod",
            "OpGroupNonUniformBallot", "OpGroupNonUniformShuffle", "OpImageRead", "OpAtomicIAdd",
            "OpLoad", "OpGroupNonUniformAll", "OpGroupNonUniformBroadcastFirst"}


def E(x):
    if x in const:
        return const[x]
    if x in expr:
        return expr[x]
    return x.lstrip("%")


def name(rid):
    return "v" + rid.lstrip("%") if rid[1:].isdigit() else rid.lstrip("%")


def buffer_ref(ptr):
    # AccessChain %ptr %buffers_k? patterns: (%209 = AccessChain buffers k) then (AccessChain %209 0 idx)
    op, a = defs.get(ptr, (None, None))
    if op != "OpAccessChain":
        return None
    base = a[1]
    if base in ("%vsharp",):
        return "PC[%s]" % E(a[3])
    bop, ba = defs.get(base, (None, None))
    if bop == "OpAccessChain" and ba[1] == "%buffers":
        idx = a[3]
        iop, ia = defs.get(idx, (None, None))
        if iop == "OpExtInst" and ia[2] == "UMin":
            idx = ia[3]
        return "B%s[%s]" % (E(ba[2]), E(idx))
    return None


for rid, op, a in insts:
    if op in SKIP or op.startswith("OpType") or op in ("OpConstant", "OpConstantTrue", "OpConstantFalse",
                                                        "OpConstantComposite", "OpVariable"):
        if op == "OpConstantComposite":
            const[rid] = "(" + ",".join(E(x) for x in a[1:]) + ")"
        continue
    e = None
    if op == "OpLabel":
        out.append("\nL%s:" % rid.lstrip("%"))
        continue
    if op in ("OpSelectionMerge",):
        out.append("  [merge L%s]" % a[0].lstrip("%"))
        continue
    if op == "OpLoopMerge":
        out.append("  [loop merge L%s continue L%s]" % (a[0].lstrip("%"), a[1].lstrip("%")))
        continue
    if op == "OpBranch":
        out.append("  goto L%s" % a[0].lstrip("%"))
        continue
    if op == "OpBranchConditional":
        out.append("  if (%s) goto L%s else L%s" % (E(a[0]), a[1].lstrip("%"), a[2].lstrip("%")))
        continue
    if op == "OpReturn":
        out.append("  return")
        continue
    if op == "OpStore":
        ref = buffer_ref(a[0]) or E(a[0])
        out.append("  %s = %s" % (ref, E(a[1])))
        continue
    if op == "OpAccessChain":
        r = buffer_ref(rid)
        e = r if r else "&" + a[1].lstrip("%") + "[" + ",".join(E(x) for x in a[2:]) + "]"
        if r is None and a[1] == "%buffers":
            e = "@B" + E(a[2])
        expr[rid] = e
        continue
    if op == "OpArrayLength":
        expr[rid] = "len(%s)" % E(a[1])
        continue
    if op == "OpLoad":
        p = a[1]
        if p.startswith("%gl_"):
            expr[rid] = p.lstrip("%")
            continue
        r = E(p)
        if r.startswith("PC["):
            expr[rid] = r
            continue
        e = r
    elif op == "OpBitcast" and rid not in phiargs:
        expr[rid] = E(a[1])
        continue
    elif op == "OpBitcast":
        e = E(a[1])
    elif op == "OpSelect":
        c, t, f = a[1], a[2], a[3]
        cop, ca = defs.get(c, (None, None))
        top, ta = defs.get(t, (None, None))
        if cop == "OpULessThan" and ca[2] in const and const[ca[2]] == "536870848" and E(f) == "0" and top == "OpLoad":
            expr[rid] = E(t)
            if uses.get(rid, 0) == 1 and rid not in phiargs:
                continue
            e = E(t)
        else:
            e = "(%s ? %s : %s)" % (E(c), E(t), E(f))
    elif op in BIN:
        e = "(%s %s %s)" % (E(a[1]), BIN[op], E(a[2]))
    elif op == "OpExtInst":
        e = "%s(%s)" % (a[2], ", ".join(E(x) for x in a[3:]))
    elif op == "OpPhi":
        e = "phi(" + ", ".join("%s@L%s" % (E(a[i]), a[i + 1].lstrip("%")) for i in range(1, len(a), 2)) + ")"
    elif op == "OpCompositeExtract":
        e = "%s.%s" % (E(a[1]), "xyzw"[int(a[2])] if len(a) == 3 and int(a[2]) < 4 else ".".join(a[2:]))
    elif op == "OpCompositeConstruct":
        e = "vec(" + ", ".join(E(x) for x in a[1:]) + ")"
    elif op == "OpGroupNonUniformBallot":
        e = "ballot(%s)" % E(a[2])
    elif op == "OpLogicalNot":
        e = "!" + E(a[1])
    elif op == "OpFNegate":
        e = "-." + E(a[1])
    elif op == "OpNot":
        e = "~" + E(a[1])
    else:
        e = "%s(%s)" % (op[2:], ", ".join(E(x) for x in a[1:] if x.startswith("%")) +
                        (" " + " ".join(x for x in a[1:] if not x.startswith("%")) if any(not x.startswith("%") for x in a[1:]) else ""))
    if rid and uses.get(rid, 0) == 1 and rid not in phiargs and op not in NOINLINE and len(e) < 160:
        expr[rid] = e
    elif rid:
        out.append("  %s = %s" % (name(rid), e))
        expr[rid] = name(rid)
    else:
        out.append("  " + e)

open(sys.argv[2], "w", encoding="utf-8").write("\n".join(out) + "\n")
