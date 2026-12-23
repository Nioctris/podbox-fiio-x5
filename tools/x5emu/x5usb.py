import os
"""MUSB controller as the X5 driver uses it, with a small host on the other end."""
import struct, zlib
class Usb:
    def __init__(s, env, log):
        s.env=env; s.log=log; s.idx=0; s.power=0; s.faddr=0; s.iin=s.iout=s.iusb=0; s.inte=[0,0]; s.usbe=0
        s.csr0=0; s.f0o=b''; s.f0i=b''; s.count0=0; s.taken=None; s.incsr=[0]*3; s.outcsr=[0]*3; s.inmax=[0]*3; s.outmax=[0]*3
        s.fi=[b'']*3; s.fo=[b'']*3; s.cnt=[0]*3; s.regs={}; s.status=False; s.host=None; s.on=False; s.acked=False; s.done=[]
    def rd(s,o,n):
        i=s.idx
        if o==0: return s.faddr
        if o==1: return s.power|(0x10 if s.stuck else 0)
        if o==2: v=s.iin; s.iin=0; return v
        if o==4: v=s.iout; s.iout=0; return v
        if o==6: return s.inte[0]
        if o==8: return s.inte[1]
        if o==0xa: v=s.iusb; s.iusb=0; return v
        if o==0xb: return s.usbe
        if o==0xe: return i
        if o==0x12: return s.csr0 if i==0 else s.incsr[i]&(255 if n==1 else 65535)
        if o==0x13: return s.incsr[i]>>8
        if o==0x16: return s.outcsr[i]&(255 if n==1 else 65535)
        if o==0x17: return s.outcsr[i]>>8
        if o==0x18: return s.count0 if i==0 else s.cnt[i]
        if 0x20<=o<0x2c:
            e=(o-0x20)//4
            if e==0: v,s.f0o=s.f0o[:n],s.f0o[n:]
            else: v,s.fo[e]=s.fo[e][:n],s.fo[e][n:]
            return int.from_bytes(v.ljust(n,b'\0'),'little')
        return s.regs.get(o,0)
    def wr(s,o,n,v):
        i=s.idx
        if o==0: s.faddr=v
        elif o==1:
            s.power=(s.power&0x10)|(v&~0x10); s.link()
        elif o==6: s.inte[0]=v
        elif o==8: s.inte[1]=v
        elif o==0xb: s.usbe=v
        elif o==0xe: s.idx=v
        elif o==0x10: s.inmax[i]=v
        elif o==0x14: s.outmax[i]=v
        elif o==0x12 and i==0:
            if v&0x40: s.csr0&=~1; s.acked=True
            if v&0x80: s.csr0&=~0x10
            if v&2: s.csr0|=2
            if v&8: s.csr0|=8
            if v&0x20: s.csr0|=0x20
            if not v&4: s.csr0&=~4
        elif o==0x12:
            if n==1: v|=s.incsr[i]&0xff00
            if v&8: s.fi[i]=b''; v&=~3
            s.incsr[i]=v&~0x48
            if v&1: s.incsr[i]|=2
        elif o==0x13: s.incsr[i]=(s.incsr[i]&255)|v<<8
        elif o==0x16:
            if n==1: v|=s.outcsr[i]&0xff00
            if v&0x10: s.fo[i]=b''; v&=~1
            s.outcsr[i]=v&~0x90
        elif o==0x17: s.outcsr[i]=(s.outcsr[i]&255)|v<<8
        elif 0x20<=o<0x2c:
            e=(o-0x20)//4; b=v.to_bytes(4,'little')[:n]
            if e==0: s.f0i+=b
            else: s.fi[e]+=b
        else:
            if o==0x7f: s.cure(3); return
            s.regs[o]=v; s.link()
    # As on the player: the pull-up needs a session (DEVCTL bit 0), which the controller
    # opens by itself only when VBUS becomes valid. The X5 sets that by hand in USBPCR.
    def vbus(s,valid):
        if valid!=s.valid: s.valid=valid; s.regs[0x60]=0x91 if valid else 0x80; s.link()
    # After it has been a host HSMODE stays set, and then there is no pull-up. What clears it
    # on the player is not known: X5_OTG_BACK=1-4 takes one of the driver's ways, 0 none.
    way=int(os.environ.get('X5_OTG_BACK','1')); closed=0
    def cure(s,way):
        if s.stuck and way==s.way: s.stuck=False; s.log('host mode forgotten'); s.link()
    def phy_reset(s):
        if s.closed>=30: s.cure(1)
    valid=True; stuck=False
    def link(s):
        on=bool(s.power&0x40 and s.regs.get(0x60,0x91)&1 and not s.stuck)
        if on and not s.on: s.log('host: device attached'); s.on=True; s.host=s.env(s)
        elif s.on and not on: s.log('host: device gone'); s.on=False; s.host=None; s.power&=~0x10
    # host side: generators which yield while they wait. An interrupt is a set bit in iin/iout/iusb.
    def irq(s): return s.on and bool(s.iusb&s.usbe or s.iin&s.inte[0] or s.iout&s.inte[1])
    def step(s):
        if s.on and s.host:
            try: next(s.host)
            except StopIteration: s.host=None; s.log('host: script done')
    def reset(s):
        for _ in range(10): yield
        s.power|=0x10; s.faddr=0; s.csr0=0; s.f0i=b''; s.incsr=[0]*3; s.outcsr=[0]*3; s.iusb|=4
        for _ in range(10): yield
    def until(s,f,what,n=4000):
        for _ in range(n):
            if f(): return
            yield
        s.log('HOST TIMEOUT '+what); raise RuntimeError('host timeout: '+what)
    def ctl(s,t,r,v,x,l,data=b''):
        s.csr0&=~0x20; s.f0i=b''; s.f0o=struct.pack('<BBHHH',t,r,v,x,l); s.count0=8; s.acked=False; s.csr0|=1; s.iin|=1
        out=b''; nm='control %02x %02x %04x'%(t,r,v)
        yield from s.until(lambda:s.acked or s.csr0&0x20,nm)
        def stalled():
            if s.csr0&0x20: s.csr0=(s.csr0&~0x2b)|4; s.iin|=1; return True
        if stalled():
            yield; return None
        if t&0x80 and l:
            while True:
                yield from s.until(lambda:s.csr0&2 or s.csr0&0x20,nm+' data')
                if stalled(): return None
                p,s.f0i=s.f0i,b''; out+=p; end=s.csr0&8; s.csr0&=~2
                if end: yield; s.csr0&=~8; s.iin|=1; break
                s.iin|=1; yield
        else:
            while data:
                p,data=data[:64],data[64:]; s.f0o=p; s.count0=len(p); s.acked=False; s.csr0|=1; s.iin|=1
                yield from s.until(lambda:s.acked or s.csr0&0x20,nm+' out')
                if stalled(): return None
            yield from s.until(lambda:s.csr0&8 or s.csr0&0x20,nm+' status')
            if stalled(): return None
            s.csr0&=~8; s.iin|=1
        yield; yield
        return out
    def bout(s,e,data):
        while True:
            p,data=data[:512],data[512:]
            yield from s.until(lambda:not s.outcsr[e]&1 and s.outmax[e],'bulk out')
            s.fo[e]=p; s.cnt[e]=len(p); s.outcsr[e]|=1; s.iout|=1<<e; yield
            if not data: return
    def bin(s,e,n):
        out=b''
        while len(out)<n:
            yield from s.until(lambda:s.incsr[e]&0x11,'bulk in')
            if s.incsr[e]&0x10: s.incsr[e]|=0x20; s.iin|=1<<e; yield; return 'stall',out
            p,s.fi[e]=s.fi[e],b''; s.incsr[e]&=~3; s.iin|=1<<e; out+=p; yield
            if len(p)<512: break
        return 'ok',out
    tag=0
    def scsi(s,lun,cdb,n=0,data=None):
        s.tag+=1; ln=len(data) if data else n
        yield from s.bout(1,struct.pack('<IIIBBB',0x43425355,s.tag,ln,0 if data else 0x80,lun,len(cdb))+cdb.ljust(16,b'\0'))
        got=b''
        if data: yield from s.bout(1,data)
        elif n:
            st,got=yield from s.bin(1,n)
            if st=='stall': yield from s.ctl(2,1,0,0x81,0); s.incsr[1]&=~0x30
        st,csw=yield from s.bin(1,13)
        sig,tag,res,ok=struct.unpack('<IIIB',csw)
        if sig!=0x53425355 or tag!=s.tag: s.log('BAD CSW '+csw.hex())
        return ok,got
def enumerate_(s):
    yield from s.reset(); d=yield from s.ctl(0x80,6,0x100,0,64)
    yield from s.reset(); yield from s.ctl(0,5,9,0,0); s.log('address %d'%s.faddr)
    d=yield from s.ctl(0x80,6,0x100,0,18); s.log('device %04x:%04x'%struct.unpack_from('<HH',d,8))
    c=yield from s.ctl(0x80,6,0x200,0,9); t=struct.unpack_from('<H',c,2)[0]; c=yield from s.ctl(0x80,6,0x200,0,t)
    ifs=[]; i=0
    while i<len(c):
        if c[i+1]==4: ifs.append('%d.%d:%02x/%02x'%(c[i+2],c[i+3],c[i+5],c[i+6]))
        i+=c[i]
    s.log('config %d of %d bytes, interfaces %s'%(len(c),t,' '.join(ifs)))
    yield from s.ctl(0,9,1,0,0); s.log('configured, address %d'%s.faddr); return ifs
def files(s):
    r=yield from s.ctl(0xa1,0xfe,0,0,1); s.log('max lun %s'%(r and r.hex()))
    for lun in range(r[0]+1 if r else 1):
        for _ in range(400):
            ok,_g=yield from s.scsi(lun,b'\0')
            if not ok: break
            yield from s.scsi(lun,bytes([3,0,0,0,18,0]),18)
            for _ in range(20): yield
            if lun: break
        s.log('lun %d ready: %s'%(lun,not ok))
        if ok: continue
        ok,g=yield from s.scsi(lun,bytes([0x12,0,0,0,36,0]),36); s.log('inquiry %r'%g[8:36])
        ok,g=yield from s.scsi(lun,bytes([0x25]),8); s.log('capacity last %d block %d'%struct.unpack('>II',g))
        if lun: continue
        for lba,n in ((0,1),(2048,64),(4096,128)):
            ok,g=yield from s.scsi(0,struct.pack('>BBIBH',0x28,0,lba,0,n),n*512)
            s.card.seek(lba*512); want=s.card.read(n*512); s.log('read %d+%d status %d %s'%(lba,n,ok,'same' if g==want else 'DIFFERENT'))
        lba=1100000; w=bytes((i*7+i//512)&255 for i in range(64*512))
        ok,g=yield from s.scsi(0,struct.pack('>BBIBH',0x2a,0,lba,0,64),0,w); s.card.flush(); s.card.seek(lba*512); s.log('write status %d %s'%(ok,'same' if s.card.read(len(w))==w else 'DIFFERENT'))
        ok,g=yield from s.scsi(0,struct.pack('>BBIBH',0x28,0,lba,0,64),64*512); s.log('read back %s'%(g==w))
    s.log('host: files checked')
    # X5_FILES=busy: a long copy, then all cards are ejected
    if os.environ.get('X5_FILES')=='busy':
        lba=1200000; w=bytes(120*512)
        n=int(os.environ.get('X5_FILES_N','150')); first=os.environ.get('X5_FILES_FREE')
        if first:
            a,b,path=first.split(',')
            with open(path,'rb') as f: f.seek(2040*512); first=(int(a),int(b),f.read(10*512))
        for k in range(n):
            yield from s.scsi(0,struct.pack('>BBIBH',0x2a,0,lba+k*120,0,120),0,w)
            if first:  # X5_FILES_FREE=first,last,image: the FSInfo free count falls
                info=bytearray(first[2]); struct.pack_into('<I',info,9*512+488,first[0]+(first[1]-first[0])*(k+1)//n)
                yield from s.scsi(0,struct.pack('>BBIBH',0x2a,0,2040,0,10),0,bytes(info))
        s.log('host: copied')
        for _ in range(6000): yield
        yield from s.scsi(0,bytes([0x1b,0,0,0,2,0])); s.log('host: ejected')
    while True:
        for _ in range(100): yield
        yield from s.scsi(0,b'\0')
def dac(s):
    r=yield from s.ctl(0x21,1,0x100,0x401,4,struct.pack('<I',96000)); s.log('rate set %s'%(r is not None))
    r=yield from s.ctl(0xa1,1,0x100,0x401,4); s.log('rate now %d'%struct.unpack('<I',r)[0])
    r=yield from s.ctl(1,11,1,s.asi,0); s.log('playback interface on: %s'%(r is not None))
    import math
    n=0; fb=0
    for k in range(100000):
        yield from s.until(lambda:not s.outcsr[1]&1 and s.outmax[1],'iso out') if k==0 else iter(())
        fr=12; b=b''.join(struct.pack('<hh',*(int(12000*math.sin((n+j)*2*math.pi*1000/96000)),)*2) for j in range(fr)); n+=fr
        if s.width==3: b=b''.join(b'\0'+b[q:q+2] for q in range(0,len(b),2))
        if s.width==4: b=b''.join(b'\0\0'+b[q:q+2] for q in range(0,len(b),2))
        if s.outcsr[1]&1: s.lost+=1
        else: s.fo[1]=b; s.cnt[1]=len(b); s.outcsr[1]|=1; s.iout|=2
        s.sent+=1
        for e in (1,2):
            if s.incsr[e]&1: s.fb[e]=s.fi[e]; s.fi[e]=b''; s.incsr[e]&=~3; s.iin|=1<<e
        yield
lost=0
def host(s):
    s.lost=s.sent=0; s.fb={}; s.width=2
    ifs=yield from enumerate_(s)
    if any('/06' in i or ':08' in i for i in ifs): yield from files(s)
    elif any(':01/02' in i for i in ifs):
        s.asi=int(next(i for i in ifs if ':01/02' in i).split('.')[0]); yield from dac(s)
    s.log('host: idle')
