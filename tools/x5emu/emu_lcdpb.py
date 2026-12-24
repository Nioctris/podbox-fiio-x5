#!/usr/bin/env python3
"""Run the X5 display driver of rockbox.elf against a model of the panel, the
GPIO port and the LCD controller, and compare what the panel shows.
Usage: emulate_lcd.py rockbox.elf NM_OUTPUT"""
import random, struct, sys
from array import array
from unicorn import *
from unicorn.mips_const import *
elf = open(sys.argv[1], 'rb').read(); sym = {}
for l in open(sys.argv[2]):
    p = l.split()
    if len(p) == 3: sym.setdefault(p[2], int(p[0], 16) & 0xffffffff)
ph, = struct.unpack_from('<I', elf, 28); n, = struct.unpack_from('<H', elf, 44)
A = lambda a: a & 0x1fffffff
W, H, STOP = 400, 360, 0x83e00000
FB = sym['lcd_static_framebuffer']; bad = 0
def ck(name, good, info=''):
    global bad; bad += not good; print('ok  ' if good else 'FAIL', name, info)

class Panel:
    """R61509-like: 16-bit index and data, two bytes each."""
    def __init__(s): s.gram = array('H', [0x1234]) * (W * H); s.reset()
    def reset(s): s.half = None; s.idx = 0; s.regs = {}; s.x = s.y = 0
    def byte(s, dc, b):
        if s.half is None or s.half[0] != dc: s.half = (dc, b); return
        v = s.half[1] << 8 | b; s.half = None
        if dc: s.data(v)
        else:
            s.idx = v
            if v == 0x202: s.x = s.regs[0x211]; s.y = s.regs[0x212]
    def data(s, v):
        if s.idx != 0x202: s.regs[s.idx] = v; return
        s.gram[s.y * H + 419 - s.x] = v
        s.x -= 1
        if s.x < s.regs[0x210]:
            s.x = s.regs[0x211]; s.y += 1
            if s.y > s.regs[0x213]: s.y = s.regs[0x212]
    def frame(s, px):
        full = [s.regs.get(r) for r in (0x210, 0x211, 0x212, 0x213)] == [60, 419, 0, 399]
        if s.idx == 0x202 and full and s.half is None and (s.x, s.y) == (419, 0): s.gram = px; return
        for v in px: s.data(v)

class Dev:
    def __init__(s):
        u = s.u = Uc(UC_ARCH_MIPS, UC_MODE_MIPS32 | UC_MODE_LITTLE_ENDIAN); u.mem_map(0, 0x4000000)
        for i in range(n):
            t, off, va, pa, fs, ms, fl, al = struct.unpack_from('<8I', elf, ph + i * 32)
            if t == 1 and fs: u.mem_write(A(va), elf[off:off + fs])
        s.p = Panel(); s.port = {q: [0xffffffff, 0] for q in range(6)}; s.cpm = {0x20: 0}; s.lcd = {}; s.err = []
        s.busy = 0; s.window = None; s.hang = False; s.frames = 0; s.mem = {A(sym[k]): bytearray(z * W * H * 4) for k, z in (('lcd_dma_frame', 2), ('lcd_strip', 3)) if k in sym}; s.fetch = 'start'; s.latched = None; s.log = []; s.wrlow = False; s.te = 'ok'; s.ring = True; s.cur = 0; s.sending = 0; s.flags = 0; s.unmasked = False; s.delays = 0; s.synced = 0; s.raw = 0; s.isr = False; s.long = (5,); s.queued = 0
        u.mmio_map(0x10000000, 0x20000, s.rd, None, s.wr, None); u.mmio_map(0x13050000, 0x1000, s.lrd, None, s.lwr, None)
        u.hook_add(UC_HOOK_CODE, s.udelay, None, sym['udelay'], sym['udelay'])
        for f in ('system_enable_irq', 'mdelay', 'yield', 'mutex_lock', 'mutex_unlock', 'backlight_hw_init', 'backlight_hw_on', 'mutex_init', 'commit_discard_dcache_range'): u.hook_add(UC_HOOK_CODE, s.stub, None, sym[f], sym[f])
        u.hook_add(UC_HOOK_CODE, s.commit, None, sym['commit_dcache_range'], sym['commit_dcache_range'])
        for f in ('commit_dcache', 'commit_discard_dcache'): u.hook_add(UC_HOOK_CODE, s.commit_all, None, sym[f], sym[f])
        s.img = array('H', [0]) * (W * H)
    def pass_(s):
        s.busy -= 1
        if not s.busy and s.fetch == 'end': s.latched = s.desc(s.next)
    def udelay(s, u, a, z, d):
        s.delays += 1
        if s.busy and not s.hang: s.pass_() # a transfer goes on whether anybody looks or not
        if s.delays % 100 == 0: t = A(sym['current_tick']); u.mem_write(t, struct.pack('<I', struct.unpack('<I', u.mem_read(t, 4))[0] + 1))
        if s.te == 'ok' and s.unmasked and s.delays % 7 == 0: s.isr = True; u.reg_write(UC_MIPS_REG_PC, sym['GPIO62']); return
        s.isr = False; s.stub(u, a, z, d)
    def stub(s, u, a, z, d): u.reg_write(UC_MIPS_REG_PC, u.reg_read(UC_MIPS_REG_RA))
    def commit(s, u, a, z, d):
        s.flush(A(u.reg_read(UC_MIPS_REG_A0)), u.reg_read(UC_MIPS_REG_A1)); s.stub(u, a, z, d)
    def commit_all(s, u, a, z, d):
        for b, m in s.mem.items(): s.flush(b, len(m))
        s.stub(u, a, z, d)
    def flush(s, a, k):
        for b, m in s.mem.items():
            if b <= a and a + k <= b + len(m):
                new = s.u.mem_read(a, k)
                if s.busy and s.window:
                    lo, hi = max(a, s.window[0]), min(a + k, s.window[1])
                    if lo < hi and new[lo - a:hi - a] != m[lo - b:hi - b]: s.err.append('frame changed while being sent')
                m[a - b:a - b + k] = new; return
        s.err.append('commit outside the frames')
    def rd(s, u, off, size, d):
        if off < 0x1000: return s.cpm.get(off, 0)
        if 0x10000 <= off < 0x10600:
            q, r = (off - 0x10000) >> 8, off & 0xff
            return s.port[q][0] if r in (0, 0x10) else s.port[q][1] if r == 0x40 else 0
        return 0
    def wr(s, u, off, size, v, d):
        if off < 0x1000: s.cpm[off] = v; return
        if not 0x10000 <= off < 0x10600: return
        q, r = (off - 0x10000) >> 8, off & 0xff; P = s.port[q]; old = P[0]
        if q == 1 and r == 0x28 and v >> 30 & 1: s.unmasked = True
        if r == 0x14: P[0] |= v
        elif r == 0x18: P[0] &= ~v
        elif r == 0x44: P[1] |= v
        elif r == 0x48: P[1] &= ~v
        else: return
        if q == 2 and not P[1] >> 19 & 1 and not old >> 19 & 1 and P[0] >> 19 & 1 and not P[0] >> 9 & 1:
            x = P[0]; s.p.byte(x >> 18 & 1, (x >> 2 & 0x3f) | (x >> 6 & 0xc0))
        if q == 4 and old >> 4 & 1 and not P[0] >> 4 & 1: s.p.reset()
    def gated(s, off):
        if s.cpm[0x20] >> 28 & 1: s.err.append(f'LCD register {off:#x} used with its clock stopped')
    def lrd(s, u, off, size, d):
        s.gated(off)
        if off in (0xa4, 0xa8) and s.busy and not s.hang:
            s.pass_()
        if off == 0xa8: return 1 if s.busy else 0
        if off == 0x54: return struct.unpack('<I', s.u.mem_read(s.next + 4, 4))[0]
        if off == 0xa4: return s.lcd.get(off, 0) | (2 if s.busy else 0)
        return s.lcd.get(off, 0)
    def lwr(s, u, off, size, v, d):
        s.gated(off); s.lcd[off] = v
        if off == 0x30 and v & 8: s.next = s.lcd.get(0x50, 0); s.latched = s.desc(s.next)
        if off == 0xac:
            pins = s.port[2][1] & 0xc30fc
            if pins != 0x830fc: s.err.append('SLCD write without the pins'); return
            if s.lcd[0xa0] >> 10 & 7 != 4: s.err.append('register access in pixel mode')
            dc = s.port[2][0] >> 18 & 1
            if dc == v >> 31: s.err.append('PC18 disagrees with the command bit')
            s.p.byte(dc, v & 0xff)
        if off == 0xa4 and v & 2:
            s.lcd[off] = v & ~2; s.dma()
    def desc(s, a): return struct.unpack('<8I', s.u.mem_read(a, 32)) if a else None
    def dma(s):
        s.frames += 1; c = s.lcd
        if s.isr: s.synced += 1
        else: s.raw += 1
        if s.busy: s.err.append('frame started during a frame')
        if c[0xa4] & 5 != 5 or not c[0x30] & 8 or c[0x100] != 0x1f or c[0x104] != 5: s.err.append('controller not set up')
        if c[0xa0] >> 10 & 7 != 3 or c[0] != 0x9000008d: s.err.append('wrong pixel width')
        if s.port[2][1] & 0xc30fc != 0x830fc: s.err.append('DMA without the pins')
        g = lambda a: struct.unpack('<8I', s.u.mem_read(a, 32))
        d0 = g(c[0x40]); d1 = g(d0[0]); f = g(s.next) if s.fetch == 'start' else s.latched; s.window = (f[1], f[1] + W * H * 4)
        home = [(b, m) for b, m in s.mem.items() if b <= f[1] and f[1] + W * H * 4 <= b + len(m)]
        if not home or (f[1] - home[0][0]) % (H * 4): s.err.append('frame outside its buffers'); return
        s.log.append((f[1] - home[0][0]) // (H * 4) if home[0][0] == A(sym.get('lcd_strip',0)) else -1)
        if (d0[3], d1[0], d1[3], d1[7]) != (0x20000000, c[0x40], 1, 0x10001): s.err.append(f'channel 0 {d0} {d1}')
        if (f[1], f[3], f[4:7], f[7]) != (f[1], W * H, (0, 0, 0), H << 16 | W): s.err.append(f'channel 1 {f}')
        if s.ring: s.next = f[0]
        if s.fetch == 'early': s.latched = s.desc(s.next)
        s.busy = random.choice(s.long)
        if s.hang: return
        b, m = home[0]; w = array('I', bytes(m[f[1] - b:f[1] - b + W * H * 4])); s.p.frame(array('H', [(x >> 8 & 0xf800) | (x >> 5 & 0x7e0) | (x >> 3 & 0x1f) for x in w]))
    def call(s, f, *a):
        u = s.u; u.reg_write(UC_MIPS_REG_SP, 0x83f00000); u.reg_write(UC_MIPS_REG_RA, STOP); u.reg_write(UC_MIPS_REG_CP0_STATUS, 0x1)
        for r, v in zip((UC_MIPS_REG_A0, UC_MIPS_REG_A1, UC_MIPS_REG_A2, UC_MIPS_REG_A3), a): u.reg_write(r, v & 0xffffffff)
        try: u.emu_start(sym[f], STOP, timeout=60_000_000)
        except UcError as e: sys.exit(f'{f}: {e} at {u.reg_read(UC_MIPS_REG_PC):#x}')
        s.queued += bool(s.busy and s.r('lcd_sync_pending') & 0xff)
        assert u.reg_read(UC_MIPS_REG_PC) == STOP, f + ' did not return'; return u.reg_read(UC_MIPS_REG_V0) & 0xff
    def r(s, name): return struct.unpack('<I', s.u.mem_read(A(sym[name]), 4))[0]
    def draw(s, x, y, w, h):
        for j in range(y, y + h):
            row = array('H', [random.getrandbits(16) for _ in range(w)]); s.img[j * W + x:j * W + x + w] = row
            s.u.mem_write(A(FB) + 2 * (j * W + x), row.tobytes())
    def shown(s):
        if s.r('lcd_sync_pending') & 0xff: s.call('lcd_dma_wait')
        """The panel, turned back into screen order."""
        g = s.p.gram; return all(g[y::H] == s.img[y * W:y * W + W] for y in range(H))
    def check(s, name): ck(name, s.shown() and not s.err, '; '.join(sorted(set(s.err))[:4])); s.err.clear()

random.seed(5); d = Dev(); d.call('lcd_set_viewport', 0); d.call('lcd_init_device'); d.call('fiiox5_lcd_gpio_delay', 0)
d.draw(0, 0, W, H); d.call('lcd_update'); d.check('GPIO: full screen')
d.draw(33, 41, 57, 19); d.call('lcd_update_rect', 33, 41, 57, 19); d.check('GPIO: small rectangle')
ck('steps cannot be skipped', d.call('fiiox5_lcd_dma_step', 2) == 0 and (d.r('lcd_bus') & 0xff) == 0)
ck('step 1', d.call('fiiox5_lcd_dma_step', 1) == 1); d.check('  screen untouched')
d.draw(5, 300, 40, 30); d.call('lcd_update_rect', 5, 300, 40, 30); d.check('  GPIO still works')
ck('step 2', d.call('fiiox5_lcd_dma_step', 2) == 1 and d.p.regs.get(0x401) == 0 and d.p.idx == 0x202)
d.draw(100, 100, 20, 20); d.call('lcd_update_rect', 100, 100, 20, 20); ck('  update held back', d.frames == 0)
ck('step 3', d.call('fiiox5_lcd_dma_step', 3) == 1 and (d.r('lcd_bus') & 0xff) == 2); d.check('DMA: first frame')
for x, y, w, h in ((0, 0, W, H), (0, 0, 1, 1), (399, 359, 1, 1), (17, 3, 9, 21), (0, 355, W, 5), (391, 0, 9, H)):
    k = d.frames; d.draw(x, y, w, h); d.call('lcd_update_rect', x, y, w, h); d.check(f'DMA: {w}x{h} at {x},{y}'); ck('  sent as one frame', d.frames == k + 1 and (d.r('lcd_bus') & 0xff) == 2)
k = d.frames; d.call('lcd_update'); ck('nothing changed, no frame sent', d.frames == k)
d.draw(380, 340, 20, 20); d.call('lcd_update_rect', 380, 340, 60, 60); d.check('DMA: clipped rectangle')
ck('back to GPIO', d.call('fiiox5_lcd_dma_step', 0) == 1 and (d.r('lcd_bus') & 0xff) == 0); d.check('GPIO: picture restored')
for i in (1, 2, 3): d.call('fiiox5_lcd_dma_step', i)
ck('steps repeated', (d.r('lcd_bus') & 0xff) == 2); d.check('DMA again'); d.busy = 0; d.hang = True; d.draw(50, 50, 80, 80); d.call('lcd_update_rect', 50, 50, 80, 80)
d.draw(60, 60, 80, 80); d.call('lcd_update_rect', 60, 60, 80, 80); d.err.clear()
ck('stuck transfer: back to GPIO by itself', (d.r('lcd_bus') & 0xff) == 0 and d.r('lcd_dma_failures') == 1 and d.r('lcd_dma_stuck') == 0x70100); d.check('  picture correct')
d = Dev(); d.call('lcd_set_viewport', 0); d.call('lcd_init_device'); d.call('fiiox5_lcd_gpio_delay', 0); d.draw(0, 0, W, H)
for i in (1, 2, 3): d.call('fiiox5_lcd_dma_step', i)
ck('DMA on', (d.r('lcd_bus') & 0xff) == 2); d.draw(0, 0, W, 40); d.call('fiiox5_lcd_emergency_update'); d.check('panic screen while DMA is on')
LOADER = {0: 0x9000008d, 0x10: 400, 0x14: 360, 0x30: 0x2000000d, 0xa0: 0xd00, 0xa4: 5, 0x100: 0x1f, 0x104: 5}
def loader(**kw):
    d = Dev(); d.lcd.update(LOADER); d.cpm[0x64] = 0x18; d.gates = 0
    for k, v in kw.items(): setattr(d, k, v)
    w = d.u; d.call('lcd_set_viewport', 0); d.call('lcd_init_device'); return d
d = loader(); ck('boot after X-Boot: DMA at once', (d.r('lcd_bus') & 0xff) == 2 and d.frames == 4 and d.cpm[0x64] == 13 and not d.cpm.get(0, 0) >> 22 & 1); d.check('  black, no noise')
ck('  two buffers, sync on', d.r('lcd_dma_double') & 0xff == 1 and d.r('lcd_sync') & 0xff == 1 and d.unmasked)
def storm(d, tag, count=60):
    k = d.synced
    for i in range(count):
        for _ in range(random.choice((1, 1, 2))):
            w, h = random.choice(((W, H), (390, 331), (random.randint(1, 60), random.randint(1, 60)))); x, y = random.randint(0, W - w), random.randint(0, H - h)
            if random.random() < .15: hid = random.randint(0, W - 9); d.draw(x, y, w, h); d.call('lcd_update_rect', x, y, w, h); d.call('lcd_update_rect', x, y, w, h)
            else: d.draw(x, y, w, h); d.call('lcd_update_rect', x, y, w, h)
        if i % 4 == 0 and (not d.shown() or d.err): break
    d.check(tag); return d.synced - k
raw = d.raw; n_s = storm(d, 'two buffers: random updates'); ck('  every frame started by the panel mark', n_s >= 60 and d.raw == raw and d.r('lcd_sync_missed') == 0, n_s)
keep = d.img[:]; d.draw(200, 200, 30, 30); hidden = d.img[:]; d.img = keep[:]
for j in range(10): d.img[j * W:j * W + 10] = array('H', [j * 77 + 5] * 10); d.u.mem_write(A(FB) + 2 * j * W, d.img[j * W:j * W + 10].tobytes())
d.call('lcd_update_rect', 0, 0, 10, 10); d.check('  drawing not updated yet stays hidden')
for x0 in (0xf800, 0x1f, 0xf800, 0xf800):
    for j in range(20): d.img[j * W:j * W + 20] = array('H', [x0] * 20); d.u.mem_write(A(FB) + 2 * j * W, d.img[j * W:j * W + 20].tobytes())
    d.call('lcd_update_rect', 0, 0, 20, 20); d.check(f'  back and forth {x0:#x}')
ck('mark line set at boot', d.p.regs[0xd] == 0x80a0); ck('mark moved', d.call('fiiox5_lcd_sync_tune', 77, 3000) == 1 and d.p.regs[0xd] == 0x804d and d.call('fiiox5_lcd_sync_tune', 512, 0) == 0); storm(d, '  random updates', 8); d.call('fiiox5_lcd_sync_tune', 160, 0)
d.te = 'dead'; d.img = array('H', bytes(d.u.mem_read(A(FB), 2 * W * H))); d.call('lcd_update'); storm(d, 'mark lost: random updates', 12); ck('  waiting given up after three', d.r('lcd_sync') & 0xff == 0 and d.r('lcd_sync_missed') == 3)
d.te = 'ok'; d.call('fiiox5_lcd_sync_set', 1); k = d.synced; storm(d, 'mark back, sync on by command', 8); ck('  synced', d.synced > k and d.r('lcd_sync') & 0xff == 1)
d.call('fiiox5_lcd_convert_bench'); storm(d, '  after convert bench', 6); d.call('fiiox5_lcd_bench'); d.draw(3, 3, 5, 5); d.call('lcd_update_rect', 3, 3, 5, 5); d.check('  after frame bench')
d.draw(9, 9, 50, 50); d.call('lcd_update'); d.call('fiiox5_lcd_gpio_delay', 0); d.draw(0, 0, W, 40); d.call('fiiox5_lcd_emergency_update'); d.check('  panic screen with a frame waiting')
d = Dev(); d.lcd.update(LOADER); d.cpm[0x64] = 0x18; d.ring = False; d.call('lcd_set_viewport', 0); d.call('lcd_init_device')
ck('controller does not alternate: one buffer', d.r('lcd_dma_double') & 0xff == 0 and (d.r('lcd_bus') & 0xff) == 2); storm(d, '  random updates', 20)
d = loader()
d.draw(0, 0, W, H); d.call('lcd_update'); d.check('  picture')
d.call('fiiox5_lcd_test_pattern'); d.img = array('H', bytes(d.u.mem_read(A(FB), 2 * W * H))); d.check('  test pattern')
ck('  red, green, blue in order', [d.img[100 * W + x] for x in (30, 100, 160, 230, 300)] == [0xf800, 0x7e0, 0x1f, 0xffff, 0])
d.call('fiiox5_lcd_gpio_delay', 0); ck('  off', d.call('fiiox5_lcd_dma_step', 0) == 1 and (d.r('lcd_bus') & 0xff) == 0); d.check('  picture')
ck('  on again without touching the clock', all(d.call('fiiox5_lcd_dma_step', i) for i in (1, 2, 3)) and d.cpm[0x64] == 13); d.check('  picture')
d = loader(hang=True); ck('boot with a stuck controller: GPIO', (d.r('lcd_bus') & 0xff) == 0 and d.r('lcd_dma_failures') == 1)
d.err.clear(); d.call('fiiox5_lcd_gpio_delay', 0); d.draw(0, 0, W, H); d.call('lcd_update'); d.check('  picture')
for name, parts, div in (('clock kept', 'abcdejk', 13), ('clock reprogrammed', 'abcdefghijk', 7)):
    d = Dev(); d.cpm[0x64] = div; d.call('lcd_set_viewport', 0); d.call('lcd_init_device'); d.call('fiiox5_lcd_gpio_delay', 0); d.draw(0, 0, W, H)
    ck(name + ': parts', all(d.call('fiiox5_lcd_dma_part', ord(c)) for c in parts + '=') and not d.call('fiiox5_lcd_dma_part', ord('z')))
    ck('  steps 2 and 3', d.call('fiiox5_lcd_dma_step', 2) == 1 and d.call('fiiox5_lcd_dma_step', 3) == 1 and d.cpm[0x64] == 13); d.check('  picture')
    d.call('fiiox5_lcd_dma_step', 0); ck('  part refused while the panel is on DMA', all(d.call('fiiox5_lcd_dma_step', i) for i in (1, 2, 3)) and not d.call('fiiox5_lcd_dma_part', ord('a'))); d.check('  step 1 again')
def boot(mode, div=0x18):
    d = Dev(); d.fetch = mode; d.lcd.update(LOADER); d.cpm[0x64] = div; d.call('lcd_set_viewport', 0); d.call('lcd_init_device'); d.draw(0, 0, W, H); d.call('lcd_update'); d.check(f'fetch at {mode}: picture'); return d
L, RR = 0x83000000, 0x83100000
def slide(d, x, y, w, h, split, lx, rx):
    u = d.u; pic = [array('H', [random.getrandbits(16) for _ in range(W * H)]) for _ in 'lr']
    for a, p in zip((L, RR), pic): u.mem_write(A(a), p.tobytes())
    u.mem_write(A(0x83f00000) + 16, struct.pack('<5I', split, L, lx, RR, rx)); d.img = array('H', d.img)
    for j in range(y, y + h):
        d.img[j * W + x:j * W + x + split] = pic[0][j * W + lx:j * W + lx + split]
        d.img[j * W + x + split:j * W + x + w] = pic[1][j * W + rx:j * W + rx + w - split]
    return d.call('lcd_slide_rect', x, y, w, h)
for mode in ('start', 'end', 'early'):
    d = boot(mode)
    ck('  empty slide accepted', slide(d, 0, 0, W, 0, 0, 0, 0) == 1)
    for off in (24, 200, 399, 400): ck(f'  slide {off} forward', slide(d, 0, 40, W, 320, W - off, off, 0) == 1); d.check('    picture')
    for off in (24, 200, 400): ck(f'  slide {off} back', slide(d, 0, 40, W, 320, off, W - off, 0) == 1); d.check('    picture')
    for _ in range(6):
        w, h = random.randint(2, W), random.randint(1, H); x, y, sp = random.randint(0, W - w), random.randint(0, H - h), random.randint(0, w)
        slide(d, x, y, w, h, sp, random.randint(0, W - max(sp, 1)), random.randint(0, W - max(w - sp, 1))); d.check(f'  slide {w}x{h} at {x},{y}')
    d.u.mem_write(A(FB), d.img.tobytes()); storm(d, '  updates after it', 6)
d = boot('end'); d.te = 'dead'; slide(d, 0, 0, W, H, 100, 300, 0); d.check('slide with the mark lost'); d.te = 'ok'
d = boot('end'); d.hang = True; d.call('fiiox5_lcd_gpio_delay', 0); [slide(d, 0, 0, W, H, k, W - k, 0) for k in (100, 200, 300)]; ck('stuck controller: slide refused', slide(d, 0, 0, W, H, 100, 300, 0) == 0 and (d.r('lcd_bus') & 0xff) == 0); d.err.clear(); d.draw(0, 0, W, H); d.call('lcd_update'); d.check('  picture by GPIO')
d = Dev(); d.call('lcd_set_viewport', 0); d.call('lcd_init_device'); ck('GPIO only: no slide', slide(d, 0, 0, W, H, 100, 300, 0) == 0)
# Several rectangles, one picture
if 'lcd_update_rects' in sym:
    for mode in ('start', 'end'):
        d = boot(mode)
        for i in range(25):
            rs = []
            for _ in range(random.randint(1, 8)):
                w, h = random.choice(((280, 3), (46, 15), (165, 165), (random.randint(1, W), random.randint(1, 60)))); rs.append((random.randint(0, W - w), random.randint(0, H - h), w, h))
            for r in rs: d.draw(*r)
            d.u.mem_write(A(0x83e80000), b''.join(struct.pack('<4i', x, y, x + w, y + h) for x, y, w, h in rs)); d.call('lcd_dma_wait'); k = d.frames
            d.call('lcd_update_rects', 0x83e80000, len(rs)); d.call('lcd_dma_wait')
            if d.frames != k + 1: d.err.append(f'{d.frames - k} frames')
            if not d.shown() or d.err: break
            if i % 5 == 4: d.draw(9, 9, 30, 30); d.call('lcd_update_rect', 9, 9, 30, 30)
        d.check(f'{len(rs)} rectangles in one frame, 25 times ({mode})')
# Transfers that last: the next picture gets in line behind them
for mode in ('start', 'end'):
    d = boot(mode); d.long = (5, 30, 60, 90); raw = d.raw; k = storm(d, f'long transfers: random updates ({mode})')
    ck('  every frame started by the panel mark', k >= 60 and d.raw == raw and d.r('lcd_sync_missed') == 0, (k, d.raw - raw, d.r('lcd_sync_missed'))); ck('  frames got in line', d.queued >= 10, d.queued)
    for i in range(20):
        w, h = random.randint(1, W), random.randint(1, H); x, y = random.randint(0, W - w), random.randint(0, H - h); d.draw(x, y, w, h); d.call('lcd_update_rect', x, y, w, h)
    d.check('  twenty in a row')
    d.long = (90,); [(d.draw(0, 0, W, 50), d.call('lcd_update_rect', 0, 0, W, 50)) for _ in range(2)]; q = d.r('lcd_sync_pending') & 0xff
    d.call('fiiox5_lcd_gpio_delay', 0); d.draw(0, 0, W, 40); d.call('fiiox5_lcd_emergency_update'); ck('  one was in line', q == 1); d.check('  panic screen then')
    d = boot(mode); d.long = (90,); d.draw(0, 0, W, 50); d.call('lcd_update_rect', 0, 0, W, 50); d.call('lcd_dma_wait'); d.hang = True; d.call('fiiox5_lcd_gpio_delay', 0)
    for i in range(4): d.draw(9, 9, 90, 90); d.call('lcd_update_rect', 9, 9, 90, 90)
    ck('  stuck with one in line: back to GPIO, queue empty', (d.r('lcd_bus') & 0xff) == 0 and d.r('lcd_sync_pending') & 0xff == 0); d.err.clear(); d.draw(0, 0, W, H); d.call('lcd_update'); d.check('  picture')
# Sleep: the panel loses its supply, and its memory and registers with it
def asleep(d): return d.r('lcd_asleep') & 0xff
def lose(d): d.p.gram = array('H', [0x5a5a]) * (W * H); d.p.reset()
if 'lcd_sleep' in sym:
    d = boot('end')
    d.u.hook_add(UC_HOOK_CODE, d.stub, None, sym['send_event'], sym['send_event'])
    for i in range(4):
        d.draw(0, 0, W, H); d.call('lcd_update'); d.call('lcd_sleep')
        ck(f'sleep {i}: display off, supply off, bus released', asleep(d) == 1 and d.p.regs.get(7) == 0 and not d.port[5][0] & 1 and not d.port[2][1] & 0xc30fc and not d.port[4][1] >> 4 & 1 and not d.err, d.err[:2])
        lose(d); k = d.frames; clk = d.call('lcd_anim_clock')
        d.draw(0, 0, W, H); d.call('lcd_update'); d.draw(7, 9, 60, 60); d.call('lcd_update_rect', 7, 9, 60, 60)
        ck('  no frames while asleep, slides accepted', d.frames == k and slide(d, 0, 0, W, H, 100, 300, 0) == 1 and d.frames == k)
        d.img = array('H', bytes(d.u.mem_read(A(FB), 2 * W * H)))
        d.call('lcd_sleep'); d.call('lcd_awake'); d.check('  awake with the current picture')
        ck('  panel set up again, supply on', asleep(d) == 0 and d.port[5][0] & 1 and d.p.regs.get(7) == 0x100 and d.p.regs[0xd] == 0x80a0 and (d.r('lcd_bus') & 0xff) == 2)
        k = d.synced; storm(d, '  random updates', 8); ck('  in step with the panel', d.synced > k and d.r('lcd_sync') & 0xff == 1)
    d.call('lcd_awake'); d.check('awake twice')
    d.call('lcd_sleep'); lose(d); d.call('fiiox5_lcd_gpio_delay', 0); d.draw(0, 0, W, 40); d.call('fiiox5_lcd_emergency_update'); d.check('panic screen from sleep')
    d = boot('end'); d.u.hook_add(UC_HOOK_CODE, d.stub, None, sym['send_event'], sym['send_event']); d.call('fiiox5_lcd_gpio_delay', 0)
    d.call('lcd_sleep'); lose(d); d.hang = True; d.draw(0, 0, W, H); d.call('lcd_awake'); d.err.clear(); d.check('controller stuck at waking: picture by GPIO')
# The player starts itself again (fiiox5_restart): the RAM is new, the hardware stays as it was
def again(d, tag):
    d.call('fiiox5_lcd_quiet')
    ck(tag + ': controller off and free, first clock back, mark masked', not d.lcd[0x30] & 8 and not d.busy and d.cpm[0x64] == 0x18 and not d.err, d.err[:2])
    e = Dev(); e.fetch = d.fetch; e.lcd = dict(d.lcd); e.cpm = dict(d.cpm); e.port = {q: list(v) for q, v in d.port.items()}; e.p = d.p
    e.lcd[0x40] = e.lcd[0x50] = 0xdead000                    # what was there is overwritten
    e.call('lcd_set_viewport', 0); e.call('lcd_init_device')
    ck('  DMA at once, two buffers, sync on', (e.r('lcd_bus') & 0xff) == 2 and e.r('lcd_dma_double') & 0xff == 1 and e.r('lcd_sync') & 0xff == 1 and e.cpm[0x64] == 13); e.check('  black, no noise')
    e.draw(0, 0, W, H); e.call('lcd_update'); e.check('  picture'); storm(e, '  random updates', 8); return e
if 'fiiox5_lcd_quiet' in sym:
    for mode in ('start', 'end', 'early'):
        d = again(again(boot(mode), f'restart ({mode})'), '  and once more')
    d = boot('end'); d.long = (90,); [(d.draw(0, 0, W, 50), d.call('lcd_update_rect', 0, 0, W, 50)) for _ in range(2)]; again(d, 'restart with a frame on its way and one in line')
    d = boot('end'); d.u.hook_add(UC_HOOK_CODE, d.stub, None, sym['send_event'], sym['send_event']); d.call('lcd_sleep'); lose(d); again(d, 'restart while the panel sleeps')
print('ALL OK' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
