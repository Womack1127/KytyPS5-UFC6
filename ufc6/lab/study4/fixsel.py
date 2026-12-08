# fixsel.py in.spvasm out.spvasm: upper-bound probe (not a valid translation): the kernel selector
# of 0df40019 (bit 13 of the per-light flags word) becomes the constant 0, so with the kernel
# config baked the PCF loop counts are constants.
import re, sys
text = open(sys.argv[1]).read()
text, n = re.subn(r'^(\s*%\w+) = OpBitFieldUExtract %uint %\w+ %uint_13 %uint_1$',
                  r'\1 = OpCopyObject %uint %uint_0', text, flags=re.M)
assert n == 1, n
open(sys.argv[2], 'w').write(text)
