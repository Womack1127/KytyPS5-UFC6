import struct, math, operator as o
f=lambda b: struct.unpack('<f',struct.pack('<I',b))[0]
bits=lambda x: struct.unpack('<I',struct.pack('<f',x))[0]
def flush(x):
    b=bits(x); return f(b&0x80000000) if (b&0x7f800000)==0 else x
MIN,NMIN=f(0x00800000),f(0x80800000)
vals=[f(b) for b in (0,0x80000000,1,0x80000001,0x007fffff,0x807fffff,0x00800000,0x80800000,0x00800001,0x3f800000,0xbf800000,0x7f800000,0xff800000,0x7fc00000,0x7f7fffff)]
nan=lambda *a: any(math.isnan(v) for v in a)
ops={'lt':o.lt,'le':o.le,'gt':o.gt,'ge':o.ge,'eq':o.eq,'ne':o.ne}
mirror={'lt':'gt','gt':'lt','le':'ge','ge':'le','eq':'eq','ne':'ne'}
table={'lt':('le',NMIN,0),'le':('lt',MIN,0),'gt':('ge',MIN,0),'ge':('gt',NMIN,0),'eq':('lt',MIN,1),'ne':('ge',MIN,1)}
def cmp(op,a,b,unord): return True if (unord and nan(a,b)) else (False if nan(a,b) else ops[op](a,b))
n=0
for unord in (0,1):
  for op in ops:
    for c in vals:
      cf=flush(c)
      for x in vals:
        for side in (0,1):
          ref=cmp(op,cf,flush(x),unord) if side==0 else cmp(op,flush(x),cf,unord)
          if bits(cf)&0x7f800000:
            new=cmp(op,cf,x,unord) if side==0 else cmp(op,x,cf,unord)
          else:
            nop,bound,mag=table[mirror[op] if side==0 else op]
            new=cmp(nop,abs(x) if mag else x,bound,unord)
          assert ref==new,(unord,op,c,x,side); n+=1
print('ok',n)
