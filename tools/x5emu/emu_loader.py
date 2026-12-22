import sys,struct
from unicorn import *; from unicorn.mips_const import *
d=open(sys.argv[1],'rb').read(); rb=open(sys.argv[2],'rb').read(); rec=open(sys.argv[3],'rb').read()
def run(d):
    u=Uc(UC_ARCH_MIPS,UC_MODE_MIPS32|UC_MODE_LITTLE_ENDIAN); u.mem_map(0,0x4000000); u.mem_write(0x1000,d)
    r={}
    def rd(u,o,s,b): return r.get(b+o,0)
    def wr(u,o,s,v,b): r[b+o]=v
    for b in (0x10000000,0x13000000): u.mmio_map(b,0x100000,rd,b,wr,b)
    hit=[]
    u.hook_add(UC_HOOK_CODE,lambda u,a,s,x:(hit.append(a),u.emu_stop()),None,0x80004000,0x80004000)
    u.reg_write(UC_MIPS_REG_SP,0x83000000); u.reg_write(UC_MIPS_REG_CP0_STATUS,0)
    try: u.emu_start(0x80001000,0xffffffff,timeout=25_000_000)
    except UcError as e: print(e,hex(u.reg_read(UC_MIPS_REG_PC)))
    return hit, bytes(u.mem_read(0x4000,len(rb)))==rb, bytes(u.mem_read(0x2000000,len(rec)))==rec
h=run(d); print('loader',[hex(x) for x in h[0]],h[1:]); assert h[0] and h[1] and h[2]
b=bytearray(d); b[0x3000+0x200000]^=1; h=run(bytes(b)); print('damaged image refused:',not h[0]); assert not h[0]; print('LOADER ALL OK')
