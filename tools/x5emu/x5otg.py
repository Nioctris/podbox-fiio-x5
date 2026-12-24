"""The other way round: a flash drive on the player's socket, the MUSB as a host.
X5_OTG=0. X5_OTG_FAULT=
vbus (VBUS error), stall (no strings), dead (no answer to SETUP),
slow (becomes ready late), empty (a reader without a card), refuse (every 50th read
refused with a stall), hang (every 50th read without an answer until a reset).
X5_OTG_IMG: what is on the drive. BULK_IN and BULK_OUT are on endpoint 1 of the MUSB.
X5_OTG_DEV=uac1 (a full speed headphone adapter) or uac2 (high speed, with feedback) plugs in a
DAC instead; what it plays goes to X5_OTG_PCM. More faults for it: no44 (refuses 44.1 kHz),
fixed (the FIFO memory cannot be moved, one packet of 512), nodac (5V fail while the player's own
DAC is off), novol (its volume cannot be set). Its buttons are pins in the script: h:201 volume up, 202 down, 203 play, 204 next, 205 previous."""
import os, struct
DEV=bytes([18,1,0,2,0,0,0,64,0x81,7,0x67,0x55,0,1,1,2,3,1])
CFG=bytes([9,2,32,0,1,1,0,0x80,100, 9,4,0,0,2,8,6,0x50,0, 7,5,0x81,2,0,2,0, 7,5,2,2,0,2,0])
def string(t): b=t.encode('utf-16le'); return bytes([len(b)+2,3])+b
STR={0:bytes([4,3,9,4]),1:string('SanDisk'),2:string('Cruzer Blade'),3:string('4C53')}
HID1=bytes.fromhex('050c0901a10185011500250109e909ea09cd09b509b67501950581027503950181 03c0'.replace(' ',''))
HID2=bytes.fromhex('050c0901a1018502150026ff0319002aff03751095018100c0')
KEYS=[0xe9,0xea,0xcd,0xb5,0xb6]
hid=lambda n,d: iface(n,0,1,3,0)+bytes([9,0x21,0,1,0,1,0x22,len(d),0, 7,5,0x84,3,64,0,1])
iface=lambda n,a,e,c,s,p=0: bytes([9,4,n,a,e,c,s,p,0])
FU1=bytes([9,0x24,6,2,1,1,1,2,0])
def as1(alt,sub,bits,mps): return iface(1,alt,1,1,2)+bytes([7,0x24,1,1,1,1,0, 17,0x24,2,1,2,sub,bits,3,0x44,0xac,0,0x80,0xbb,0,0,0x77,1, 9,5,1,9,mps&255,mps>>8,1,0,0, 7,0x25,1,1,0,0,0])
def config(body,n): return bytes([9,2,(len(body)+9)&255,(len(body)+9)>>8,n,1,0,0x80,50])+body
DACS={'uac1':(bytes([18,1,0,2,0,0,0,64,0xcb,0x0e,0xd9,0x20,0,1,1,2,3,1]),
    config(iface(0,0,0,1,1)+bytes([9,0x24,1,0,1,30,0,1,1])+FU1+iface(1,0,0,1,2)+as1(1,2,16,384)+as1(2,3,24,576)+hid(3,HID1),3)),
 'uac2':(bytes([18,1,0,2,0xef,2,1,64,0xcb,0x0e,0xda,0x20,0,1,1,2,3,1]),
    config(iface(0,0,0,1,1,0x20)+bytes([9,0x24,1,0,2,1,40,0,0, 8,0x24,0x0a,9,3,7,0,0, 18,0x24,6,2,1,15,0,0,0,0,0,0,0,0,0,0,0,0])+iface(1,0,0,1,2,0x20)
     +iface(1,1,2,1,2,0x20)+bytes([16,0x24,1,1,0,1,1,0,0,0,2,3,0,0,0,0, 6,0x24,2,1,4,24, 7,5,1,5,0,1,1, 8,0x25,1,0,0,0,0,0, 7,5,0x81,0x11,4,0,4])+hid(3,HID2),3))}
class Otg:
    def __init__(s,regs,acc,pins,axp,log):
        s.regs,s.acc,s.pins,s.axp,s.log=regs,acc,pins,axp,log
        s.way=int(os.environ['X5_OTG']); s.fault=os.environ.get('X5_OTG_FAULT','')
        s.ses=s.on=s.lit=False; s.wait=0; s.irq=0; s.power=0; s.csr=0; s.fifo=b''; s.out=b''; s.reply=b''; s.addr=s.newaddr=0; s.faddr=0; s.cnt=0
        s.idx=0; s.img=os.environ.get('X5_OTG_IMG'); s.img=open(s.img,'rb') if s.img else None
        s.size=os.fstat(s.img.fileno()).st_size//512 if s.img else 1000
        s.txcsr=s.rxcsr=s.rxcnt=0; s.txf=s.rxf=b''; s.b1=[0]*8; s.togd=[0,0]; s.togh=[0,0]; s.halt=[False,False]; s.queue=[]; s.hung=False; s.reads=0; s.sect=0; s.tur=0; s.sensed=(0,0,0)
        s.kind=os.environ.get('X5_OTG_DEV',''); s.sound=s.kind in DACS; s.dev,s.cfg=DACS.get(s.kind,(DEV,CFG)); s.hs=s.kind!='uac1'
        s.iin=s.iout=0; s.inte=[0,0]; s.fn=s.owed=0; s.pk=[]; s.alt=0; s.rate=48000 if s.fault=='no44' else 0; s.sent=s.bytes=s.missed=0; s.sizes={}; s.request=None; s.regs2={}; s.started=False; s.keys=None; s.key_rx=0; s.key_f=b''; s.key_n=0; s.vol={}; s.b2={}; s.dark=0
        s.out_pcm=open(os.environ['X5_OTG_PCM'],'wb') if s.sound and 'X5_OTG_PCM' in os.environ else None
    # The sound: a packet for every frame, an interrupt when one has gone
    def isoch(s): return s.b1[0]>>4&3==1
    def depth(s): return 2 if s.regs2.get(0x62)==0x17 else 1
    def frames(s,steps):
        s.owed+=(80 if s.hs else 10); n,s.owed=divmod(s.owed,steps); return n
    def irqs(s): return s.iin&s.inte[0] or s.iout&s.inte[1]
    def buttons(s):
        now=[i for i in range(5) if 201+i in s.pins]
        if now==s.keys or not s.key_rx&0x20 or s.key_rx&1: return
        if s.keys is not None or now:
            s.key_f=bytes([1,sum(1<<i for i in now)]) if not s.hs else bytes([2,*(KEYS[now[0]] if now else 0).to_bytes(2,'little')])
            s.key_n=len(s.key_f); s.key_rx=1
            if s.b2.get(0x1c)!=(0x74 if s.hs else 0xb4) or s.b2.get(0x94)!=s.addr: s.log('otg: BAD buttons set-up %s addr %d'%(s.b2,s.addr))
        s.keys=now
    def frame(s):
        s.fn+=1
        if s.on: s.buttons()
        if not s.on or not s.isoch() or not s.inte[0]&2: return
        if s.pk:
            p=s.pk.pop(0); s.iin|=2; s.started=True
            if not s.alt: s.log('otg: BAD packet for setting 0')
            if s.b1[0]!=(0x51 if s.hs else 0x91) or s.b1[1]!=s.addr: s.log('otg: BAD stream set-up %s addr %d'%(s.b1,s.addr))
            s.sent+=1; s.bytes+=len(p); s.sizes[len(p)]=s.sizes.get(len(p),0)+1
            if s.out_pcm: s.out_pcm.write(p)
        elif s.started: s.missed+=1; s.log('otg: a frame without a packet%s'%(', the PCM lock is held' if s.env_locked() else ''))
        if s.hs and s.rxcsr&0x20 and s.fn%8==0:
            s.rxf=struct.pack('<I',s.rate*65536//8000+40); s.rxcnt=4; s.rxcsr=1; s.iout|=2
    def summary(s): return 'otg: DAC setting %d, %d Hz, %d packets, %d bytes, %d frames without one, sizes %s'%(s.alt,s.rate,s.sent,s.bytes,s.missed,s.sizes)
    def data(s,d):
        t,r,v,x,l=s.request
        if r==1 and v==0x100 and (t==0x22 or t==0x21 and x>>8==9):
            hz=int.from_bytes(d,'little')
            if s.fault!='no44' or hz!=44100: s.rate=hz
            s.log('otg: rate %d'%hz)
        elif r==1 and v>>8==2:
            s.vol[v&255]=struct.unpack('<h',d)[0] if s.fault!='novol' else 0
            s.log('otg: volume %d of channel %d'%(struct.unpack('<h',d)[0],v&255))
        elif r==1: s.log('otg: feature %04x of %04x = %s'%(v,x,d.hex()))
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
            s.lit=lit; s.log('otg: 5V %s (session %d, controller %d, by hand %d)'%('on' if lit else 'off',s.ses,func,high))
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
        s.dark=s.dark+1 if s.fault=='nodac' and s.on and s.env_asleep() else 0
        if s.dark==20: s.on=False; s.irq|=0x20; s.wait=0; s.log('otg: device lost its power')
        if s.wait==200 and s.ses:
            if s.fault=='vbus': s.irq|=0x80
            elif way==s.way: s.on=True; s.irq|=0x10; s.addr=0; s.log('otg: device on, way %d'%way)
    def devctl(s): return (1 if s.ses else 0)|(4|0x18 if s.ses and s.lit else 0)|(0x40 if s.on else 0)
    def rd(s,o,n):
        if o==0: return s.faddr
        if o==1: return s.power|(0x10 if s.hs and s.on and s.power&0x20 and s.addr is not None and s.was else 0)
        if o==0xa: v=s.irq; s.irq=0; return v
        if o==0x60: return s.devctl()
        if o==0xe: return s.idx
        if o==2: v=s.iin; s.iin=0; return v
        if o==4: v=s.iout; s.iout=0; return v
        if o==0xc: return (s.fn//8 if s.hs else s.fn)&0x7ff
        if o==0x1f: return (0 if s.fault=='fixed' else 4) if s.idx==0 else 0x99
        if o==0x79: return 0x6b
        if o in (0x62,0x63,0x64,0x66): return s.regs2.get(o,0)
        if s.idx==2 and o==0x16: return s.key_rx
        if s.idx==2 and o==0x18: return s.key_n
        if o==0x28: v,s.key_f=s.key_f[:n],s.key_f[n:]; return int.from_bytes(v.ljust(n,b'\0'),'little')
        if o==0x12 and s.idx and s.sound: return s.txcsr&~3|(1 if len(s.pk)>=s.depth() else 0)|(2 if s.pk else 0)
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
        elif o==6: s.inte[0]=v
        elif o==8: s.inte[1]=v
        elif o in (0x62,0x63,0x64,0x66):
            if s.fault!='fixed' and s.idx==1: s.regs2[o]=v
        elif o==0x24: s.txf+=v.to_bytes(4,'little')[:n]
        elif o==0x12: s.csr0(v) if s.idx==0 else s.tx(v)
        elif s.idx==2 and o in (0x16,0x12,0x1a,0x1b,0x1c,0x1d,0x14,0x10):
            if o==0x16:
                if v&0x10: s.key_f=b''
                s.key_rx=v&0x20
            s.b2[o]=v
        elif o in (0x94,0x96,0x97): s.b2[o]=v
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
        else:
            if s.sound and s.fifo: s.data(s.fifo)
            s.fifo=b''
    def setup(s):
        t,r,v,x,l=struct.unpack('<BBHHH',s.fifo); s.fifo=b''; s.reply=b''; s.request=(t,r,v,x,l)
        if r==5: s.newaddr=v
        elif r==6 and t==0x80:
            k,i=v>>8,v&255; d={1:s.dev,2:s.cfg}.get(k) if k!=3 else (None if s.fault=='stall' else (string('Headphone adapter') if s.sound and i==2 else STR.get(i)))
            s.reply=None if d is None else d[:l]
        elif r==9: s.log('otg: configured %d'%v); s.togd=[0,0]; s.halt=[False,False]
        elif t==0x81 and r==6 and v==0x2200 and s.sound: s.reply=(HID2 if s.hs else HID1)[:l]
        elif t==1 and r==11: s.alt=v; s.log('otg: interface %d setting %d'%(x,v))
        elif s.sound and t in (0xa2,0xa1) and r in (0x81,1) and v==0x100 and (t==0xa2 or x>>8==9): s.reply=s.rate.to_bytes(4,'little')[:l]
        elif s.sound and t==0xa1 and v>>8==2 and r==(1 if s.hs else 0x81): s.reply=struct.pack('<h',s.vol.get(v&255,0))
        elif s.sound and t==0xa1 and v>>8==2 and r in (0x82,0x83,0x84): s.reply=struct.pack('<h',(-15360,0,256)[r-0x82])
        elif s.sound and t==0xa1 and r==2 and v==0x100: s.reply=struct.pack('<H6I',2,44100,44100,0,48000,48000,0)[:l]
        elif s.sound and t==0xa1 and r==2: s.reply=struct.pack('<HhhH',1,-20480,0,256)[:l]
        elif s.sound and t==0xa1 and r==0x83: s.reply=b'\0\0'
        elif s.sound and t&0x80==0 and r==1 and l: pass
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
        if v&8: s.txf=b''; s.pk=[]
        s.txcsr=v&0x2000
        if s.sound and s.isoch():
            if v&1:
                if len(s.txf)>(1024 if s.depth()==2 else 512): s.log('otg: BAD packet of %d'%len(s.txf))
                s.pk.append(s.txf); s.txf=b''
            if len(s.pk)>=s.depth(): s.txcsr|=1
            if s.pk: s.txcsr|=2
            return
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
        if not v&0x20 or s.sound: return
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
