"""The other way round: a flash drive on the player's socket, the MUSB as a host.
X5_OTG=0. X5_OTG_FAULT=
vbus (VBUS error), stall (no strings), dead (no answer to SETUP),
slow (becomes ready late), empty (a reader without a card), refuse (every 50th read
refused with a stall), hang (every 50th read without an answer until a reset).
X5_OTG_IMG: what is on the drive. BULK_IN and BULK_OUT are on endpoint 1 of the MUSB."""
import os, struct
DEV=bytes([18,1,0,2,0,0,0,64,0x81,7,0x67,0x55,0,1,1,2,3,1])
CFG=bytes([9,2,32,0,1,1,0,0x80,100, 9,4,0,0,2,8,6,0x50,0, 7,5,0x81,2,0,2,0, 7,5,2,2,0,2,0])
def string(t): b=t.encode('utf-16le'); return bytes([len(b)+2,3])+b
STR={0:bytes([4,3,9,4]),1:string('SanDisk'),2:string('Cruzer Blade'),3:string('4C53')}
class Otg:
    def __init__(s,regs,acc,pins,axp,log):
        s.regs,s.acc,s.pins,s.axp,s.log=regs,acc,pins,axp,log
        s.way=int(os.environ['X5_OTG']); s.fault=os.environ.get('X5_OTG_FAULT','')
        s.ses=s.on=s.lit=False; s.wait=0; s.irq=0; s.power=0; s.csr=0; s.fifo=b''; s.out=b''; s.reply=b''; s.addr=s.newaddr=0; s.faddr=0; s.cnt=0
        s.idx=0; s.img=os.environ.get('X5_OTG_IMG'); s.img=open(s.img,'rb') if s.img else None
        s.size=os.fstat(s.img.fileno()).st_size//512 if s.img else 1000
        s.txcsr=s.rxcsr=s.rxcnt=0; s.txf=s.rxf=b''; s.b1=[0]*8; s.togd=[0,0]; s.togh=[0,0]; s.halt=[False,False]; s.queue=[]; s.hung=False; s.reads=0; s.sect=0; s.tur=0; s.sensed=(0,0,0)
    def bit(s,g,b): return s.acc.get(g,(0,0))[0]>>b&1
    def step(s):
        # as a device with the PHY of a host: VBUS is the real one
        host=s.regs.get(0x1000003c,0)>>31
        s.usb.closed=s.usb.closed+1 if host and not s.usb.regs[0x60]&1 and 22 not in s.pins else 0
        if s.regs.get(0x10000020,0)&4: s.usb.cure(4)
        if host and not s.ses:
            real=bool(s.axp[0]&0x20) and not s.lit
            if real and s.usb.power&0x40: s.usb.cure(2)
            s.usb.vbus(real)
        # 5V: the supply, and DRVVBUS by the controller or by hand
        func=s.bit(0x10010440,10); high=s.bit(0x10010410,10) and s.bit(0x10010460,10)
        lit=bool(s.bit(0x10010210,28) and (s.ses and func or high))
        if lit!=s.lit:
            s.lit=lit; s.log('otg: 5V %s'%('on' if lit else 'off'))
            if lit and s.axp[0]&0xa0: s.log('otg: BAD 5V AGAINST EXTERNAL POWER')
            if lit and 22 not in s.pins: s.log('otg: BAD 5V WITHOUT ADAPTER')
            s.axp[0]=s.axp[0]&~0x20|(0x20 if lit else 0); s.wait=0
        v=(5000 if lit else 0)
        v=v*10//17; s.axp[0x5a],s.axp[0x5b]=v>>4,v&15
        if not lit or 22 not in s.pins:
            if s.on: s.on=False; s.irq|=0x20; s.queue=[]; s.log('otg: device gone, %d reads, %d sectors'%(s.reads,s.sect))
            return
        if s.axp[0x33]&0x80 and s.wait==150: s.log('otg: BAD charging from own 5V')
        s.wait+=1
        mode=s.regs.get(0x1000003c,0)>>31
        way=1 if high else 0 if mode else 2
        if s.wait==200 and s.ses:
            if s.fault=='vbus': s.irq|=0x80
            elif way==s.way: s.on=True; s.irq|=0x10; s.addr=0; s.log('otg: device on, way %d'%way)
    def devctl(s): return (1 if s.ses else 0)|(4|0x18 if s.ses and s.lit else 0)|(0x40 if s.on else 0)
    def rd(s,o,n):
        if o==0: return s.faddr
        if o==1: return s.power|(0x10 if s.on and s.power&0x20 and s.addr is not None and s.was else 0)
        if o==0xa: v=s.irq; s.irq=0; return v
        if o==0x60: return s.devctl()
        if o==0xe: return s.idx
        if o==0x12: return s.csr if s.idx==0 else s.txcsr
        if o==0x16: return s.rxcsr
        if o==0x18: return s.cnt if s.idx==0 else s.rxcnt
        if o==0x24: v,s.rxf=s.rxf[:n],s.rxf[n:]; return int.from_bytes(v.ljust(n,b'\0'),'little')
        if o==0x20: v,s.out=s.out[:n],s.out[n:]; return int.from_bytes(v.ljust(n,b'\0'),'little')
        return 0
    was=False
    def wr(s,o,n,v):
        if o==0: s.faddr=v
        elif o==1:
            if v&8 and not s.power&8: s.log('otg: bus reset')
            if s.power&8 and not v&8: s.was=True; s.addr=0
            s.power=v&~0x10
        elif o==0x60:
            s.usb.regs[0x60]=v&1|0x90; s.ses=bool(v&1)
            if v&1: s.usb.stuck=True
            s.was=s.was and s.ses
        elif o==0x20: s.fifo+=v.to_bytes(4,'little')[:n]
        elif o==0xe: s.idx=v
        elif o==0x24: s.txf+=v.to_bytes(4,'little')[:n]
        elif o==0x12: s.csr0(v) if s.idx==0 else s.tx(v)
        elif o==0x16: s.rx(v)
        elif o in (0x1a,0x1c):
            if s.idx: s.b1[o-0x1a]=v
        elif o in (0x88,0x8c): s.b1[o&4|1]=v
    def csr0(s,v):
        s.csr=0
        if not v&0x22: return
        if not s.on or s.fault=='dead' or s.faddr!=s.addr: s.csr=0x10; s.fifo=b''; s.log('otg: no answer at %d'%s.faddr); return
        if v&8 and v&2: s.setup()
        elif v&0x40:
            if v&0x20: s.csr=1; s.cnt=0; s.out=b''
            if s.newaddr: s.addr,s.newaddr=s.newaddr,0; s.log('otg: address %d'%s.addr)
        elif v&0x20:
            if s.reply is None: s.csr=4; return
            s.out,s.reply=s.reply[:64],s.reply[64:]; s.cnt=len(s.out); s.csr=1
        else: s.fifo=b''
    def setup(s):
        t,r,v,x,l=struct.unpack('<BBHHH',s.fifo); s.fifo=b''; s.reply=b''
        if r==5: s.newaddr=v
        elif r==6:
            k,i=v>>8,v&255; d={1:DEV,2:CFG}.get(k) if k!=3 else (None if s.fault=='stall' else STR.get(i))
            s.reply=None if d is None else d[:l]
        elif r==9: s.log('otg: configured %d'%v); s.togd=[0,0]; s.halt=[False,False]
        elif t==0xa1 and r==0xfe: s.reply=b'\0'
        elif t==0x21 and r==0xff: s.queue=[]; s.hung=False; s.log('otg: drive reset')
        elif t==2 and r==1: i=x>>7&1; s.halt[i]=False; s.togd[i]=0
        elif t&0x80: s.reply=None
    # Bulk. togd and togh are the data toggles of the drive and the controller, 0 out, 1 in.
    def usable(s,i):
        ok=s.on and s.b1[(0,2)[i]]==(0x60|(2,1)[i]) and s.b1[(1,5)[i]]==s.addr
        if not ok: s.log('otg: BAD bulk set-up %s addr %d'%(s.b1,s.addr))
        return ok
    def tx(s,v):
        if v&0x40: s.togh[0]=0
        if v&8: s.txf=b''
        s.txcsr=v&0x2000
        if not v&1: return
        if not s.usable(0): s.txcsr|=4; return
        if s.halt[0]: s.txcsr|=0x20; return
        d,s.txf=s.txf,b''
        if s.togd[0]!=s.togh[0]: s.log('otg: BAD toggle out')
        else: s.togd[0]^=1; s.command(d)
        s.togh[0]^=1
    def rx(s,v):
        if v&0x80: s.togh[1]=0
        if v&0x10: s.rxf=b''
        s.rxcsr=v&0x20 if not v&1 else s.rxcsr
        if not v&0x20: return
        if not s.usable(1): s.rxcsr=4; return
        if s.halt[1]: s.rxcsr=0x40; return
        if s.hung or not s.queue: return     # NAK for ever
        d=s.queue.pop(0)
        if d is None: s.halt[1]=True; s.rxcsr=0x40; return
        if s.togd[1]!=s.togh[1]: s.log('otg: BAD toggle in')
        s.togd[1]^=1; s.togh[1]^=1; s.rxf=d; s.rxcnt=len(d); s.rxcsr=1
    def command(s,d):
        if len(d)!=31 or d[:4]!=b'USBC': s.log('otg: BAD command %s'%d.hex()); s.halt=[True,True]; return
        tag,n=struct.unpack('<II',d[4:12]); c=d[15:31]; op=c[0]; out=b''; bad=None
        if op==0:
            s.tur+=1
            if s.fault=='empty': bad=(2,0x3a,0)
            elif s.fault=='slow' and s.tur<8: bad=(2,4,1)
        elif op==3: k,a,q=s.sensed; out=bytes([0x70,0,k,0,0,0,0,10,0,0,0,0,a,q,0,0,0,0])
        elif op==0x12: out=bytes([0,0x80,4,2,31,0,0,0])+b'SanDisk Cruzer Blade    1.00'
        elif op==0x25: out=struct.pack('>II',s.size-1,512)
        elif op==0x28:
            a,l=struct.unpack('>I',c[2:6])[0],struct.unpack('>H',c[7:9])[0]; s.reads+=1; s.sect+=l
            if a+l>s.size or l*512!=n: s.log('otg: BAD read %d+%d, %d bytes'%(a,l,n)); bad=(5,0x21,0)
            elif s.fault=='refuse' and s.reads%50==0: bad=(3,0x11,0)
            elif s.fault=='hang' and s.reads%50==0: s.hung=True; return
            else: s.img.seek(a*512); out=s.img.read(l*512)
        else: s.log('otg: BAD command %02x'%op); bad=(5,0x20,0)
        s.sensed=bad or (0,0,0); out=b'' if bad else out[:n]
        s.queue=[out[i:i+512] for i in range(0,len(out),512)]+([None] if n and len(out)<n else [])+[b'USBS'+struct.pack('<IIB',tag,n-len(out),1 if bad else 0)]
