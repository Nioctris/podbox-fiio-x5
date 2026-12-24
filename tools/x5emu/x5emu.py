"""Runs a whole X5 Rockbox image: memory, tick, card, buttons, sound DMA,
screen. Drivers for the card, the I2C bus and the panel are replaced; the rest
is the real code. x5emu.py ELF NM CARD OUTDIR SCRIPT
SCRIPT: comma separated, w:TICKS | k:PIN[:TICKS] | u | d | s:NAME"""
import struct, sys, time
from unicorn import *
from unicorn.mips_const import *
elf=open(sys.argv[1],'rb').read(); names=[]
sym={}; every={}
for l in open(sys.argv[2]):
    p=l.split()
    if len(p)==3:
        a=int(p[0],16)&0xffffffff; sym.setdefault(p[2],a); every.setdefault(p[2],[]).append(a)
        if p[1] in 'tTwW': names.append((a,p[2]))
names.sort()
import bisect
def where(a):
    i=bisect.bisect(names,(a,'~'))-1
    return '%08x %s+%x'%(a,names[i][1],a-names[i][0]) if i>=0 else hex(a)
P=lambda a:a&0x1fffffff
STOP=0x82000000   # the recovery area, which nothing uses
u=Uc(UC_ARCH_MIPS,UC_MODE_MIPS32|UC_MODE_LITTLE_ENDIAN)
u.mem_map(0,0x4000000)
ph,=struct.unpack_from('<I',elf,28); n,=struct.unpack_from('<H',elf,44)
for i in range(n):
    t,off,va,pa,fs,ms,fl,al=struct.unpack_from('<8I',elf,ph+i*32)
    if t==1 and fs: u.mem_write(P(va),elf[off:off+fs])
card=open(sys.argv[3],'r+b'); import os
card2=open(os.environ['CARD2'],'r+b') if os.environ.get('CARD2') else None; out=sys.argv[4]
R=u.reg_read; Wr=u.reg_write
A0,A1,A2,A3,V0,SP,RA,PC=UC_MIPS_REG_A0,UC_MIPS_REG_A1,UC_MIPS_REG_A2,UC_MIPS_REG_A3,UC_MIPS_REG_V0,UC_MIPS_REG_SP,UC_MIPS_REG_RA,UC_MIPS_REG_PC
def ret(v=0): Wr(V0,v&0xffffffff)   # the function itself is just a return
w32=lambda a:struct.unpack('<I',u.mem_read(P(a),4))[0]
regs={}; pins={}; log=[]; unknown={}
tick=0; dma=None; pcm=0; pcmsum=0; stats={'rd':0,'wr':0,'upd':0,'slide':0}
OSTB=0
acc={}
usb=otg=None
# A slice can end right after an access and before its instruction counts as done. It then runs
# again with the same registers, which a FIFO must not see.
# The PC inside of a hook can be that of the instruction before, so look at the one that is next.
REGS=[2+i for i in range(1,32)]; access=[None,0,0]; again=[False]; repeats=[0]
def once(a,f):
    if again[0]: again[0]=False; repeats[0]+=1; return access[1]
    access[0]=u.reg_read_batch(REGS); access[2]=a; access[1]=f(); return access[1]
def repeated():
    if access[0] is None or u.reg_read_batch(REGS)!=access[0]: return False
    w=w32(R(PC)); b=w>>21&31; d=w&0xffff; d-=(d&0x8000)<<1
    return w>>26 in (32,33,35,36,37,40,41,43) and b and access[0][b-1]+d&0x1fffffff==access[2]
hostmode=lambda: u.mem_read(P(sym['host_active']),1)[0]
def rd(uc,off,size,base):
    a=base+off
    if usb and 0x13440000<=a<0x13441000:
        if otg and hostmode(): return once(a,lambda: otg.rd(a&0xfff,size))
        return usb.rd(a&0xfff,size)
    if 0x10010000<=a<0x10010600 and (a&0xff)==0:
        port=(a-0x10010000)>>8; v=0xffffffff
        for p in pins:
            if p>>5==port: v&=~(1<<(p&31))
        # The ID contact floats low, as on the player, unless the PHY is that of a host
        if otg and port==0 and not (regs.get(0x1000003c,0)>>28==0xf and regs.get(0x10000024,0)&0x80): v&=~(1<<22)
        return v
    if a==0x10002000+0xe4: return int((time.time()*3e6)%30000)      # OST counter
    if a==0x10002000+0x10: return 0
    if a==0x10002000+0x40+0x28 or a==0x10002000+0x68: return int(time.time()*187500)&0xffff
    if a==0x13420000+0x10+0x20*AIC: return regs.get(a,0)
    if a==0x10003000: return regs.get(a,0)|0x80   # RTC: write ready
    if a==0x10000030: return regs.get(a,0)|1<<6
    v=regs.get(a)
    if v is None: unknown[a]=unknown.get(a,0)+1; return 0
    return v
def wr(uc,off,size,val,base):
    global dma
    a=base+off
    if usb and 0x13440000<=a<0x13441000:
        if otg and hostmode(): once(a,lambda: otg.wr(a&0xfff,size,val))
        else: usb.wr(a&0xfff,size,val)
        return
    if '--audio' in sys.argv and (a<0x10000100 or 0x10020000<=a<0x10021000 or 0x13420300<=a<0x13420400) and tick<3000:
        seq.write('t%d %x=%x %s\n'%(tick,a,val,where(R(PC)).split()[1].split('+')[0]))
    if '--audio' in sys.argv:
        if 0x10010000<=a<0x10010600 and a&0xff in (0x14,0x18):
            for (p,b),nm in PN.items():
                if (a-0x10010000)>>8==p and val>>b&1: print('  t%d %s -> %d'%(tick,nm,a&0xff==0x14),where(R(PC)).split()[1])
        if a in (0x10000030,0x10000060,0x10020030,0x10020000,0x10020004): print('  t%d reg %x = %x'%(tick,a,val))
    if 0x10010000<=a<0x10010600 or 0x10001000<=a<0x10001040:
        g=a&~15 if a>=0x10010000 else (4 if a&0x3f in (8,12) else a&0x3f)
        ini=0xffffffff if a<0x10010000 else 0
        if a>=0x10010000:
            old=acc.get(g,(0,0)); m=val
            if a&15==4: acc[g]=(old[0]|m,old[1]|m)
            elif a&15==8: acc[g]=(old[0]&~m,old[1]|m)
        else:
            o=a&0x3f
            if o in(8,12): old=acc.get(4,(0,0)); acc[4]=(old[0]|val if o==8 else old[0]&~val,old[1]|val)
    if a==0x10003000+0x3c: regs[a]=val|0x80000000; return
    if 0x10010000<=a<0x10010600 and a&0xff in (0x14,0x18) and bin(val).count('1')>16: print('!! BAD: port %d, %d pins at once set %s, at'%((a-0x10010000)>>8,bin(val).count('1'),'high' if a&0xff==0x14 else 'low'),where(R(PC)))
    was=regs.get(a,0); regs[a]=val
    if usb and a==0x1000003c and was&~val&1<<22 and not val>>31: usb.phy_reset()
    if usb and a==0x1000003c and not val>>31: usb.vbus(bool(val>>24&1))
AIC=0
if '--usb' in sys.argv:
    sys.path.insert(0,os.path.dirname(os.path.abspath(sys.argv[0]))); import x5usb
    regs.update({0x1000003c:0x439921ff,0x10000040:0x02000120,0x10000044:0x80})   # as read on the player
    usb=x5usb.Usb(x5usb.host,lambda m:print('  t%d usb: %s'%(tick,m))); usb.card=open(sys.argv[3],'rb',buffering=0); usb.regs[0x60]=0x91
u.mmio_map(0x10000000,0x100000,rd,0x10000000,wr,0x10000000)
u.mmio_map(0x13000000,0x500000,rd,0x13000000,wr,0x13000000)
DIE=('panicf','UIE','exception_handler','cache_error','tlb_refill_handler','system_reboot','power_off')
patches=[]
def hook(name,fn):
    if name not in sym: print('no symbol',name); return
    for a in every[name]:
        if name not in DIE: u.mem_write(P(a),struct.pack('<II',0x03e00008,0)); patches.append(P(a))
        u.hook_add(UC_HOOK_CODE,lambda uc,a,s,d:fn(),None,a,a)
# clocks: 576 MHz as on the player
regs[0x10000010]=0x48000520; regs[0x10000000]=0x42222220
for f,v in (('__cpm_get_pllout',480000000),('__cpm_get_cclk',480000000),('__cpm_get_pllout2',240000000),('__cpm_get_hclk',160000000),('__cpm_get_mclk',160000000),('__cpm_get_pclk',80000000),('__cpm_get_pll1out',240000000)): hook(f,lambda v=v:ret(v))
hook('udelay',lambda:ret())
hook('mdelay',lambda:ret())
# card
CI=sym['card']
def sdinit():
    ret(0)
import re
secs=max(600*2048,*(os.path.getsize(f.name)//512 for f in (card,card2) if f))
def info(drive): pass
CUT=int(os.environ.get('X5_CUT','1000000000'))
def rw(write):
    drive,start,cnt,buf=R(A0),R(A1),R(A2),R(A3)
    sp=R(SP)
    if WIDE: start,cnt,buf=R(A2)|R(A3)<<32,w32(sp+16),w32(sp+20)
    if (drive!=0 and not (drive==1 and card2)) or start+cnt>secs or cnt<=0: print('BAD card access',drive,start,cnt,where(R(RA))); ret(-1); return
    if 'last_disk_activity' in sym: u.mem_write(P(sym['last_disk_activity']),struct.pack('<I',tick))
    f=card2 if drive else card; f.flush(); f.seek(start*512)
    if write and 'X5_WRITES' in os.environ: print('write',stats['wr'],cnt)
    if write:
        n=min(cnt,CUT-stats['wr'])      # X5_CUT=N: the power is lost after N sectors
        f.write(bytes(u.mem_read(P(buf),n*512))); f.flush(); stats['wr']+=cnt
        if n<cnt or stats['wr']==CUT: print('power lost, tick',tick,'after',CUT,'sectors',flush=True); os._exit(0)
    else: u.mem_write(P(buf),f.read(cnt*512)); stats['rd']+=cnt
    ret(0)
WIDE='--wide' in sys.argv
if '--audio' in sys.argv:
    hook('__sd_init_device' if '__sd_init_device' in sym else '__sd_init_device.isra.0',lambda:ret(0))
else: hook('sd_init',sdinit)
seq=open(out+'/seq.txt','w')
hook('sd_read_sectors',lambda:rw(0)); hook('sd_write_sectors',lambda:rw(1))
hook('sd_present',lambda:ret(R(A0)==0 or card2 is not None))
def sdinfo():
    drive,p=(R(A0),R(A1)); u.mem_write(0x3ff0000,b'Rockbox\0Card\0000.00\0'); u.mem_write(P(p),struct.pack('<IIIII',512,secs if drive==0 or card2 else 0,0x83ff0000,0x83ff0008,0x83ff000d)); ret()
if 'sd_get_info' in sym: hook('sd_get_info',sdinfo)
# I2C
axp={0:0x00,1:0x40,0x12:0x4d,0x30:0x60,0x33:0xc8,0x32:0x46,0x78:0xd8,0x79:0x08,0x82:0xff}
def i2cr():
    dev,reg,buf,c=R(A0),R(A1),R(A2),R(A3)
    u.mem_write(P(buf),bytes(axp.get(reg+i,0) for i in range(c))); ret(0)
def i2cw():
    dev,reg,buf,c=R(A0),R(A1),R(A2),R(A3)
    for i,b in enumerate(u.mem_read(P(buf),c)): axp[reg+i]=b
    ret(0)
I2COK=True
for f in ('i2c_readmem',): hook(f,i2cr)
def i2cw2():
    b=u.mem_read(P(R(A1)),R(A2))
    for i,v in enumerate(b[1:]): axp[b[0]+i]=v
    ret(0)
hook('i2c_write',i2cw2)
hook('i2c_init',lambda:ret())
# screen
W,H=400,360
screen=bytearray(W*H*2); lastdraw=[0]
def upd(full):
    if full: x,y,w,h=0,0,W,H
    else: x,y,w,h=R(A0),R(A1),R(A2),R(A3)
    x,y,w,h=[v-(1<<32) if v>>31 else v for v in (x,y,w,h)]
    fb=u.mem_read(P(sym['lcd_static_framebuffer']),W*H*2)
    for r in range(max(y,0),min(y+h,H)):
        a,b=(r*W+max(x,0))*2,(r*W+min(x+w,W))*2
        if b>a: screen[a:b]=fb[a:b]
    stats['upd']+=1; ret()
def slide():
    x,y,w,h=R(A0),R(A1),R(A2),R(A3); sp=R(SP); split,l,lx,r,rx=[w32(sp+16+4*i) for i in range(5)]
    for q in range(y,y+h):
        a=bytes(u.mem_read(P(l+(q*W+lx)*2),split*2))+bytes(u.mem_read(P(r+(q*W+rx)*2),(w-split)*2))
        screen[(q*W+x)*2:(q*W+x+w)*2]=a
    stats['slide']+=1
    if stats['slide']%6==3 and len(slides)<4: slides.append(1); shot('slide%d'%len(slides))
    ret(1)
slides=[]
hook('lcd_init_device',lambda:ret())

def updheld(): # as the driver does: the hold behind lcd-slide.h gets it first
    upd(0)
    if 'lcd_hold_rect' in sym: Wr(PC,sym['lcd_hold_rect'])
hook('lcd_update_rect',updheld); hook('lcd_update',lambda:upd(1))
if 'lcd_update_rects' in sym: hook('lcd_update_rects',lambda:upd(0))
if 'lcd_slide_rect' in sym: hook('lcd_slide_rect',slide)
for f in ('backlight_hw_init',): hook(f,lambda:ret(1))
hook('backlight_hw_brightness',lambda:ret())
lit=[1]
import os,atexit
if os.environ.get('PROFILE'): # PROFILE=function,tick: instructions by function from its entry to its return, after that tick
    pf,pt=os.environ['PROFILE'].split(','); pt=int(pt); import bisect,collections
    prof=collections.Counter(); pst={'ra':None,'n':0}; adr=sorted((v&0x1fffffff,k) for k,v in sym.items() if v>=0x80000000); ks=[a for a,_ in adr]
    def pblk(uc,a,n,_):
        a&=0x1fffffff
        if pst['ra'] is None:
            if a==sym[pf]&0x1fffffff and tick>=pt: pst['ra']=R(RA)&0x1fffffff; pst['n']+=1
            else: return
        elif a==pst['ra']: pst['ra']=None; return
        prof[adr[bisect.bisect_right(ks,a)-1][1]]+=n//4
    u.hook_add(UC_HOOK_BLOCK,pblk)
    atexit.register(lambda:print('profile',pf,'calls',pst['n'],'each',sum(prof.values())//max(pst['n'],1),[(k,v//max(pst['n'],1)) for k,v in prof.most_common(22)]))
if os.environ.get('GAP'): # GAP=function,tick: work of the calling thread from each return of it to its next entry, by function; gaps over 20000 instructions
    gf,gt=os.environ['GAP'].split(','); gt=int(gt); import bisect,collections
    gadr=sorted((v&0x1fffffff,k) for k,v in sym.items() if v>=0x80000000); gks=[a for a,_ in gadr]
    G={'on':0,'ra':None,'c':collections.Counter(),'m':collections.Counter(),'all':[]}
    def gblk(uc,a,n,_):
        a&=0x1fffffff
        if a==sym[gf]&0x1fffffff:
            if G['on'] and sum(G['c'].values())>3000: G['all'].append((tick,G['c'],G['m']))
            G['on']=0; G['ra']=R(RA)&0x1fffffff if tick>=gt else None; return
        if a==G['ra']: G['ra']=None; G['on']=1; G['c']=collections.Counter(); G['m']=collections.Counter()
        if G['on']: G['c'][gadr[bisect.bisect_right(gks,a)-1][1]]+=n//4
    def gstart(uc,a,n,_):
        if tick>=gt and not G.get('h'): G['h']=u.hook_add(UC_HOOK_BLOCK,gblk); u.ctl_flush_tb() if hasattr(u,'ctl_flush_tb') else None
    u.hook_add(UC_HOOK_CODE,gstart,None,sym[gf],sym[gf])
    def gout():
        n=max(len(G['all']),1); t=collections.Counter()
        for _,c,_m in G['all']: t+=c
        print('gap',gf,'long ones',len(G['all']),'at',[x[0] for x in G['all']][-20:],'instructions each',sum(t.values())//n)
        print('  '+' '.join('%s=%.1f'%(k,v/n) for k,v in t.most_common()))
    atexit.register(gout)
for f in filter(None,os.environ.get('RECTS','').split(',')): # RECTS=function,...: its last calls with x, y, width, height
    L=[]; u.hook_add(UC_HOOK_CODE,lambda uc,a,n,L:L.append((tick,R(A0),R(A1),R(A2),R(A3),where(R(RA)).split()[1])),L,sym[f],sym[f])
    atexit.register(lambda f=f,L=L:print('rects',f,len(L),*L[-int(os.environ.get('LAST',70)):],sep='\n '))
for f in filter(None,os.environ.get('TICKS','').split(',')): # TICKS=function,...: when each is called
    L=[]; u.hook_add(UC_HOOK_CODE,lambda uc,a,n,L:L.append(tick),L,sym[f],sym[f])
    atexit.register(lambda f=f,L=L:print('ticks',f,len(L),L[-400:]))
for f in filter(None,os.environ.get('COUNT','').split(',')): # COUNT=function,...: instructions in it alone, per call
    i=sorted(set(sym.values())); a0=sym[f]; a1=next(x for x in i if x>a0); c=[0,0]
    def cnt(uc,a,n,c): c[0]+=n//4; c[1]+=(a&0x1fffffff)==(c_a[id(c)]&0x1fffffff)
    c_a=globals().setdefault('c_a',{}); c_a[id(c)]=a0
    u.hook_add(UC_HOOK_BLOCK,cnt,c,a0,a1-1)
    atexit.register(lambda f=f,c=c:print('count',f,'calls',c[1],'instructions each',c[0]//max(c[1],1)))
def light(v):
    if lit[0]!=v: print('  t%d light %s'%(tick,'on' if v else 'OFF'))
    lit[0]=v; ret()
hook('backlight_hw_on',lambda:light(1)); hook('backlight_hw_off',lambda:light(0))
for f in ('lcd_sleep','fiiox5_audiohw_sleep','fiiox5_audiohw_wake','sys_poweroff'):
    if f in sym: u.hook_add(UC_HOOK_CODE,lambda uc,a,s,d:print('  t%d %s'%(tick,where(a).split()[1])),None,sym[f],sym[f])
if 'fiiox5_usb_phy' in sym: u.hook_add(UC_HOOK_CODE,lambda uc,a,s,d:print('  t%d usb phy %d'%(tick,R(A0))),None,sym['fiiox5_usb_phy'],sym['fiiox5_usb_phy'])
def shot(name):
    import zlib
    rows=bytearray()
    for y in range(H):
        rows.append(0)
        for x in range(W):
            v=screen[(y*W+x)*2]|screen[(y*W+x)*2+1]<<8
            rows+=bytes(((v>>11)*255//31,((v>>5)&63)*255//63,(v&31)*255//31))
    c=lambda t,d:struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
    open('%s/%s.png'%(out,name),'wb').write(b'\x89PNG\r\n\x1a\n'+c(b'IHDR',struct.pack('>IIBBBBB',W,H,8,2,0,0,0))+c(b'IDAT',zlib.compress(bytes(rows)))+c(b'IEND',b''))
# sound
def pstart():
    global dma; dma=[R(A0),R(A1)]; ret()
def pstop():
    global dma; dma=None; ret()
real='--audio' in sys.argv
if not real:
    for f in ('sink_dma_init','sink_dma_postinit','sink_set_freq'): hook(f,lambda:ret())
else:
    regs[0x10000030]=0x1000|1<<10; regs[0x10000010]=0x60098520
    PN={(0,25):'LINE_MUTE',(1,12):'HP_MUTE',(5,5):'HP_POWER',(2,28):'ANALOG',(4,6):'ROUTE0',(5,9):'ROUTE1'}
    def wreg(uc,a,sz,d): print('  t%d DAC reg %d = %02x'%(tick,R(A0)>>8,R(A1)&0xff),where(R(RA)).split()[1])
    u.hook_add(UC_HOOK_CODE,wreg,None,sym['pcm1792_write_reg'],sym['pcm1792_write_reg'])
if 0: pass
# panics
dead=[]
def rdstr(a):
    b=bytearray()
    while len(b)<200:
        c=u.mem_read(P(a)+len(b),1)[0]
        if not c: break
        b.append(c)
    return b.decode('latin1')
def die(k):
    def f():
        args=[R(A0),R(A1),R(A2),R(A3)]
        dead.append(k); print('!!',k,[hex(a) for a in args],'from',where(R(RA)))
        if k=='panicf': print('   ',rdstr(args[2]) if 0x80000000<=args[2]<0x84000000 else '', rdstr(args[0]), '| a1:', rdstr(args[1]) if 0x80000000<=args[1]<0x84000000 else args[1])
        sp=R(SP); st=struct.unpack('<200I',u.mem_read(P(sp),800))
        print('   stack:',[where(v) for v in st if 0x80004000<=v<0x80280000 and v%4==0][:14]); u.emu_stop()
    return f
for f in ('panicf','UIE','exception_handler','cache_error','tlb_refill_handler','system_reboot','power_off'):
    if f in sym: hook(f,die(f))
if '--logf' in sys.argv and '_logf' in sym: u.hook_add(UC_HOOK_CODE,lambda uc,a,s,d:print('logf',rdstr(R(A0))),None,sym['_logf'],sym['_logf'])
exc=[]
def intr(uc,no,d):
    exc.append(no)
    if no in (16,17): u.emu_stop(); return   # break etc
    print('!! exception',no,'at',where(R(PC)),'ra',where(R(RA)),'regs a0-3',[hex(R(x)) for x in (A0,A1,A2,A3)]); dead.append('exc'); u.emu_stop()
u.hook_add(UC_HOOK_INTR,intr)
def bad(uc,ty,a,s,v,d):
    print('!! bad memory',ty,hex(a),'at',where(R(PC)),'ra',where(R(RA))); dead.append('mem'); return False
u.hook_add(UC_HOOK_MEM_INVALID,bad)
def call(*a):
    # What an interrupted access gave is kept for when it runs again
    kept=access[:],again[0]; again[0]=False
    try: return call_(*a)
    finally: access[:],again[0]=kept
def call_(addr,*args):
    ctx=u.context_save()
    Wr(SP,ISR); Wr(RA,STOP)
    for r,v in zip((A0,A1,A2,A3),args): Wr(r,v)
    Wr(UC_MIPS_REG_CP0_STATUS,R(UC_MIPS_REG_CP0_STATUS)&~1)
    u.emu_start(addr,STOP,timeout=3000000); v=R(V0)
    if R(PC)!=STOP: print('!! interrupt handler',where(addr),'does not return: pc',where(R(PC)),'ra',where(R(RA)),'interrupted at',where(pc),[hex(R(2+i)) for i in range(30)]); dead.append('isr')
    u.context_restore(ctx); return v
ISR=sym['_irqstackend']-64

script=[]
for c in sys.argv[5].split(','):
    script.append(c.split(':'))
until=300; pressed=None; events=[]
FWD,BACK=None,None
import random
rnd=random.Random(int(os.environ.get('SEED','0')))
def more():
    if 'SEED' in os.environ:
        script.extend([['k',rnd.choice(['SELECT','SELECT','SELECT','BACK','PREV','NEXT','SHORTCUT','VOL_UP','VOL_DOWN']),rnd.choice(['6','6','6','60'])],['d'],['u' if rnd.random()<.3 else 'd'],['d'],['w',str(rnd.choice([5,30,120]))]])
def step_script():
    global until,pressed
    if tick<until: return True
    if pressed is not None: pins.pop(pressed,None); pressed=None; until=tick+8; return True
    if not script: more()
    if not script: return False
    c=script.pop(0)
    if c[0]=='w': until=tick+int(c[1])
    elif c[0]=='k': pressed=KEYS[c[1]]; pins[pressed]=1; until=tick+(int(c[2]) if len(c)>2 else 8)
    elif c[0] in 'ud':
        a=P(sym['wheel_steps']); u.mem_write(a,struct.pack('<i',1 if c[0]=='u' else -1)); until=tick+5
        if 'wheel_edges' in sym: # what the games read: four edges a step, clockwise positive
            a=P(sym['wheel_edges']); u.mem_write(a,struct.pack('<i',struct.unpack('<i',u.mem_read(a,4))[0]+(-4 if c[0]=='u' else 4)))
    elif c[0]=='p': u.mem_write(P(sym[c[1]]),struct.pack('<I',(int(c[2][1:])+tick if c[2][0]=='+' else int(c[2],0))&0xffffffff))   # +N: N ticks from now
    elif c[0]=='b': u.mem_write(P(sym[c[1]]),bytes([int(c[2],0)]))
    elif c[0]=='h': pins[int(c[1])]=1        # a pin low until l:PIN
    elif c[0]=='l': pins.pop(int(c[1]),None)
    elif c[0]=='x': axp[int(c[1],0)]=int(c[2],0)
    elif c[0]=='r': print('tick',tick,'words',c[1],[hex(w32(sym[c[1]]+4*i)) for i in range(int(c[2]))])
    elif c[0]=='s': shot(c[1]); print('shot %s tick %d real %.1fs'%(c[1],tick,time.time()-T0),dict(stats),'pcm',pcm,'bytes sum',pcmsum)
    return True
waiting=[0]
def onwait(uc,a,sz,d): waiting[0]=a+4; uc.emu_stop()
m=bytes(u.mem_read(0x4000,0x280000)); o=-1
while (o:=m.find(struct.pack('<I',0x42000020),o+1))>=0:
    if o%4==0: u.hook_add(UC_HOOK_CODE,onwait,None,0x80004000+o,0x80004000+o)
if 'X5_OTG' in os.environ:
    import x5otg; otg=x5otg.Otg(regs,acc,pins,axp,lambda m:print('  t%d %s'%(tick,m))); otg.usb=usb; otg.env_locked=lambda: 'locked' in sym and w32(sym['locked']); otg.env_asleep=lambda: u.mem_read(P(sym['fiiox5_audiohw_asleep']),1)[0]
KEYS={'POWER': 59, 'SELECT': 171, 'SHORTCUT': 123, 'BACK': 137, 'PREV': 113, 'NEXT': 136, 'VOL_UP': 95, 'VOL_DOWN': 93}
flush=[0]; trace=os.open(out+'/trace.txt',os.O_CREAT|os.O_WRONLY|os.O_TRUNC); lastcodec=['']
def oncodec(uc,a,sz,d): lastcodec[0]=(lastcodec[0]+' '+rdstr(R(A0)))[-300:]
if 'codec_load_file' in sym: u.hook_add(UC_HOOK_CODE,oncodec,None,sym['codec_load_file'],sym['codec_load_file'])
def onflush(uc,a,sz,d):
    if flush[0]==2: flush[0]=0
    else: flush[0]=1; uc.emu_stop()
for f in ('commit_discard_idcache','discard_icache'):
    if f in sym: u.hook_add(UC_HOOK_CODE,onflush,None,sym[f],sym[f])
# The player started itself from the RAM (fiiox5_restart): the same program again, for it is hooked by address
restarts=[]
def onstart(uc,a,sz,d):
    same=bytes(u.mem_read(0x4000,0x1000))==first
    D_=0x13420000
    print('  t%d started again: same program %s, irq %s, lcd ctrl %x clock %x, dma on %s, card power %s, 5V %s, msc clocks %x'%(tick,same,'on' if R(UC_MIPS_REG_CP0_STATUS)&1 else 'off',
        regs.get(0x13050030,0),regs.get(0x10000064,0),[i for i in range(12) if regs.get(D_+(i//6)*0x100+i%6*0x20+0x10,0)&1],bool(acc.get(0x10010510,(0,0))[0]>>7&1),regs.get('5v'),regs.get(0x10000020,0)&0x808))
    if not same: dead.append('other program'); u.emu_stop(); return
    for p in patches: u.mem_write(p,struct.pack('<II',0x03e00008,0))
    regs.pop(0x10002034,None); regs.pop(0x100020e0,None); restarts.append(tick); flush[0]=1; uc.emu_stop()
first=bytes(u.mem_read(0x4000,0x1000))
u.hook_add(UC_HOOK_CODE,lambda uc,a,sz,d:onstart(uc,a,sz,d) if not (restarts and restarts[-1]==tick) else None,None,0x80004000,0x80004000)
def branch(w):
    op=w>>26
    return op in (1,2,3,4,5,6,7,20,21,22,23) or (op==0 and (w&63) in (8,9)) or op==17 and (w>>21&31)==8
T0=time.time(); pc=sym['main']; u.mem_write(P(sym['stackbegin']),struct.pack('<I',0xdeadbeef)*((sym['stackend']-sym['stackbegin'])//4)); Wr(SP,sym['stackend']); Wr(UC_MIPS_REG_CP0_STATUS,0x1000fc00); slices=0; idle=0
LIMIT=float(next((x[8:] for x in sys.argv if x.startswith('--limit=')),'55'))
hist={}; D=0x13420000; cur=None; left=size=0; gaps=0; starts=0; sound=open(out+'/pcm.raw','wb')
USTEP=int(os.environ.get('USTEP','1')); UDIV=int(os.environ.get('UDIV','4')); uslice=0; credit=0.0; soft=0; skipped=0
# Unicorn sometimes misses the end of a slice and runs on without the tick
import threading
kicks=0
def watchdog():
    global kicks
    last=-1
    while True:
        time.sleep(.4)
        if slices==last and time.time()-T0>2: kicks+=1; u.emu_stop()
        last=slices
threading.Thread(target=watchdog,daemon=True).start()
while not dead and time.time()-T0<LIMIT:
    try: u.emu_start(pc,0xffffffff,timeout=3000)
    except UcError as e:
        # A slice that ends by its time limit can report this without any access
        if not dead and e.errno==UC_ERR_READ_UNMAPPED and 0x80000000<=R(PC)<0x84000000 and soft<1e9:
            soft+=1
        else: print('!!',e,'at',where(R(PC)),'ra',where(R(RA)),[hex(R(2+i)) for i in range(32)]); dead.append('uc'); break
    pc=R(PC); again[0]=repeated(); access[0]=None; slices+=1; k=where(pc).split()[1].split('+')[0]; hist[k]=hist.get(k,0)+1
    os.pwrite(trace,('%08x ra %08x tick %d %-300s\n'%(pc,R(RA),tick,lastcodec[0])).encode(),0)
    if dead: break
    if flush[0]==1: u.ctl_flush_tb(); flush[0]=2; continue
    # Stopped before a delay slot (one on the next page): the CPU still knows the branch
    if branch(w32(pc-4)): skipped+=1; continue
    st=R(UC_MIPS_REG_CP0_STATUS)
    if waiting[0]: pc=waiting[0]; waiting[0]=0; Wr(PC,pc); idle+=1
    elif not st&1 or st&6: continue
    if 'current_tick' in sym and regs.get(0x10002000+0x34) is None and (tick==0 or restarts) and 0x100020e0 not in regs: continue
    if usb:
        for _ in range(USTEP):
            usb.step()
            if otg: otg.step()
            if usb.irq(): call(sym['OTG'])
            if otg and otg.sound and hostmode():
                for _ in range(otg.frames(USTEP*UDIV)):
                    otg.frame()
                    if otg.irqs(): call(sym['OTG'])
        uslice+=1
        if uslice%UDIV: continue
    regs_tick=call(sym['TCU0']); tick+=1
    if '--marks' in sys.argv and tick*62//100!=(tick-1)*62//100: call(sym['GPIO62'])   # the panel's frame mark; set lcd_bus and lcd_sync
    cs=regs.get(D+0x10,0)
    if cs&1 and not cs&8 and not w32(sym['play_lock']):
        if cur!=(regs.get(D),starts): cur=(regs.get(D),starts); left=regs.get(D+8,0)*{0:4,1:1,2:2,3:16,4:32}[(regs.get(D+0x14,0)>>8)&7]; size=left
        left-=1764
        while left<=0:
            b=u.mem_read(regs[D],size); pcm+=size; pcmsum=(pcmsum+sum(b[1::64]))&0xffffffff; sound.write(b)
            regs[D+0x10]=(regs[D+0x10]|8)&~1; call(sym['DMA0'])
            if not regs[D+0x10]&1: cur=None; break
            size=regs[D+8]*{0:4,1:1,2:2,3:16,4:32}[(regs[D+0x14]>>8)&7]; left+=size; cur=(regs[D],starts)
        if cur is None: gaps+=1
    if not step_script(): break
if otg and otg.sound: print(otg.summary())
print('end tick',tick,'restarts',restarts,'real %.1f'%(time.time()-T0),'slices',slices,'idle',idle,stats,'pcm',pcm,'stops',gaps,'skipped',skipped,'kicks',kicks,'repeats',repeats[0],'dead',dead,'pc',where(pc))
print('busy in',sorted(hist.items(),key=lambda x:-x[1])[:8])
print('unknown regs',{hex(a):c for a,c in sorted(unknown.items(),key=lambda x:-x[1])[:12]})
shot('last')
res={}
STK=[l.split() for l in open(sys.argv[2]) if '_stack' in l or 'thread_stack' in l]
allb=sorted({int(l.split()[0],16)&0xffffffff for l in open(sys.argv[2]) if len(l.split())==3})
for a,t,nm in STK+[('%x'%sym['stackbegin'],'b','main')]:
    a=int(a,16)&0xffffffff
    if t not in 'bB' : continue
    e=sym['stackend'] if nm=='main' else allb[bisect.bisect(allb,a)]
    d=struct.unpack('<%dI'%((e-a)//4),u.mem_read(P(a),(e-a)//4*4)); f=0
    while f<min(4,len(d)) and d[f]!=0xdeadbeef: f+=1     # a thread's stack starts at an aligned address
    if f==min(4,len(d)): f=0
    while f<len(d) and d[f]==0xdeadbeef: f+=1
    if f: res[nm]='%d of %d free'%(f*4,e-a)
print('stacks',res)
if real: print('AIC/DMA at the end',{hex(a):hex(regs.get(a,0)) for a in (0x10020000,0x10020004,0x10020010,0x10020030,0x10000030,0x10000060,0x10000020,0x10000028,D,D+4,D+8,D+0xc,D+0x10,D+0x14,0x13420300,0x13420310)})
import json; json.dump({hex(a):v for a,v in regs.items()},open(out+'/regs.json','w')); json.dump({hex(k):v for k,v in axp.items()},open(out+'/axp.json','w'))
json.dump({str(k):v for k,v in acc.items()},open(out+'/acc.json','w'))
