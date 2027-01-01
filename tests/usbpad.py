#!/usr/bin/env python3
"""A made-up USB controller, keyboard or mouse for QEMU (usb-redir), to try kernel/usbinput.cpp without one.
   usbpad.py SOCKET KIND     -- scripts/qemu-run.py starts it when PAD=KIND is set
   Descriptors and reports after the published protocols. It presses its buttons one after the other."""
import os, select, socket, struct, sys, time

def dev(vid, pid, cls=0, mps0=64): return struct.pack('<BBHBBBBHHHBBBB', 18, 1, 0x200, cls, 0, 0, mps0, vid, pid, 0x100, 1, 2, 0, 1)
def itf(n, c, s, p, *eps, hid=None, alt=0):
    d = struct.pack('<9B', 9, 4, n, alt, len(eps), c, s, p, 0)
    if hid is not None: d += struct.pack('<BBHBBBH', 9, 0x21, 0x111, 0, 1, 0x22, len(hid))
    for a, mps in eps: d += struct.pack('<BBBBHB', 7, 5, a, 3, mps, 4)
    return d, (n, c, s, p, eps, hid)

KBD = bytes([5,1,9,6,0xa1,1,0x85,2,5,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,0x95,1,0x75,8,0x81,3,0x95,6,0x75,8,0x15,0,0x25,0x73,5,7,0x19,0,0x29,0x73,0x81,0,0xc0])
MOUSE = bytes([5,1,9,2,0xa1,1,0x85,3,9,1,0xa1,0,5,9,0x19,1,0x29,5,0x15,0,0x25,1,0x95,5,0x75,1,0x81,2,0x95,1,0x75,3,0x81,1,5,1,0x16,1,0x80,0x26,0xff,0x7f,0x75,16,0x95,2,9,0x30,9,0x31,0x81,6,0x15,0x81,0x25,0x7f,0x75,8,0x95,1,9,0x38,0x81,6,0xc0,0xc0])
# a controller with its buttons and sticks in one report, a second one for the home button and a third for the battery
MULTI = bytes([5,1,9,5,0xa1,1,0x85,4,0x15,0,0x26,0xff,0,0x75,8,0x95,4,9,0x30,9,0x31,9,0x32,9,0x35,0x81,2,9,0x39,0x15,0,0x25,7,0x75,4,0x95,1,0x81,0x42,0x75,4,0x81,3,5,9,0x19,1,0x29,13,0x15,0,0x25,1,0x75,1,0x95,13,0x81,2,0x75,3,0x95,1,0x81,3,
               0x85,5,5,6,9,0x20,0x26,0xff,0,0x75,8,0x95,1,0x81,2,0xc0])
DRAGON = bytes.fromhex('05010904a101a10275089505150026ff00350046ff00093009300930093009318102750495012507463b0165140900814265007501950a2501450105091901290a81020600ff7501950a2501450109018102c0a1027508950446ff0026ff0009029102c0c0')
TWIN = bytes.fromhex('05010904a1018501a10275089504150026ff00350046ff0009320935093009318102750495012507463b0165140939814265007501950c2501450105091901290c81020600ff750195082501450109018102c0a1027508950446ff0026ff0009029102c0c005010904a1018502a10275089504150026ff00350046ff0009320935093009318102750495012507463b0165140939814265007501950c2501450105091901290c81020600ff750195082501450109018102c0a1027508950446ff0026ff0009029102c0c0')
MEDIA = bytes([5,12,9,1,0xa1,1,0x85,3,0x15,0,0x26,0xff,3,0x19,0,0x2a,0xff,3,0x75,16,0x95,1,0x81,0,0xc0])

def le(*v): return struct.pack('<%dh' % len(v), *v)
def x360(k):
    b = [(1,0),(2,0),(4,0),(8,0),(16,0),(32,0),(64,0),(128,0),(0,1),(0,2),(0,4),(0,16),(0,32),(0,64),(0,128)]
    r = lambda a=0, c=0, lt=0, rt=0, s=(0,0,0,0): bytes([0, 20, a, c, lt, rt]) + le(*s) + bytes(6)
    return ([r(*q) for q in b] + [r(lt=255), r(rt=255), r(s=(-32768,0,0,0)), r(s=(0,32767,0,0)), r(s=(0,0,32767,0))])[k] if 0 <= k < 20 else r()
def gip(k):
    b = [(0,1),(0,2),(0,4),(0,8),(4,0),(8,0),(0,64),(0,128),(0,16),(0,32),None,(16,0),(32,0),(64,0),(128,0)]
    r = lambda a=0, c=0, lt=0, rt=0, s=(0,0,0,0): bytes([0x20, 0, k & 255, 14, a, c]) + struct.pack('<HH', lt, rt) + le(*s)
    if k == 10: return bytes([7, 0x30, 1, 2, 1, 0x5b])
    return ([r(*(q or ())) for q in b] + [r(lt=1023), r(rt=1023), r(s=(-32768,0,0,0)), r(s=(0,32767,0,0)), r(s=(0,0,32767,0))])[k] if 0 <= k < 20 else r()
def ds(k, five=0):
    f = [(0,0,0),(4,0,0),(6,0,0),(2,0,0),(8,32,0),(8,16,0),(8,64,0),(8,128,0),(8,1,0),(8,2,0),None,(0x28,0,0),(0x48,0,0),(0x18,0,0),(0x88,0,0),(8,4,0),(8,8,0)]
    def r(h=8, c=0, p=0, s=(128,128,128,128)):
        x = bytearray(64); x[0] = 1; x[1:5] = bytes(s); o = 8 if five else 5; x[o] = h; x[o+1] = c; x[o+2] = p
        if not five: x[7] |= (k & 63) << 2
        return bytes(x)
    if k == 10: return r(p=1)
    f[10] = (8,0,0)
    return ([r(*q) for q in f] + [r(s=(0,128,128,128)), r(s=(128,0,128,128)), r(s=(128,128,255,128))])[k] if 0 <= k < 20 else r()
def ps3(k):
    bits = {0:(2,16),1:(2,64),2:(2,128),3:(2,32),4:(2,8),5:(2,1),6:(2,2),7:(2,4),8:(3,4),9:(3,8),10:(4,1),11:(3,64),12:(3,32),13:(3,128),14:(3,16),15:(3,1),16:(3,2)}
    x = bytearray(49); x[0] = 1; x[6:10] = b'\x80' * 4
    if k in bits: x[bits[k][0]] = bits[k][1]
    if k == 17: x[6] = 0
    if k == 18: x[7] = 0
    if k == 19: x[8] = 255
    return bytes(x)
def switch(k):
    bits = {0:(5,2),1:(5,1),2:(5,8),3:(5,4),4:(4,2),5:(4,1),6:(4,8),7:(4,4),8:(5,64),9:(3,64),10:(4,16),11:(3,4),12:(3,8),13:(3,1),14:(3,2),15:(5,128),16:(3,128)}
    x = bytearray(64); x[0] = 0x30; lx = ly = rx = ry = 2048
    if k in bits: x[bits[k][0]] = bits[k][1]
    if k == 17: lx = 600
    if k == 18: ly = 3500
    if k == 19: rx = 3500
    for o, a, b in ((6, lx, ly), (9, rx, ry)): x[o] = a & 255; x[o+1] = a >> 8 | (b & 15) << 4; x[o+2] = b >> 4
    return bytes(x)
def xbox(k):
    x = bytearray(20); x[1] = 20
    if 0 <= k < 8: x[2] = 1 << k
    if 11 <= k < 15: x[4 + k - 11] = 255
    if k == 8: x[9] = 255
    if k == 9: x[8] = 255
    if k == 15: x[10] = 255
    if k == 16: x[11] = 255
    x[12:20] = le(-32768 if k == 17 else 0, 32767 if k == 18 else 0, 32767 if k == 19 else 0, 0)
    return bytes(x)
def multi(k):
    x = bytearray([4, 128, 128, 128, 128, 15, 0, 0])
    if k < 4 and k >= 0: x[5] = (0, 4, 6, 2)[k]
    b = {11:0,12:1,13:2,14:3,8:4,9:5,15:6,16:7,5:8,4:9,6:10,7:11,10:12}
    if k in b: x[6] = 1 << b[k] & 255; x[7] = 1 << b[k] >> 8
    if k == 17: x[1] = 0
    if k == 18: x[2] = 0
    if k == 19: x[3] = 255
    return bytes(x)
def dragon(k):
    x = bytearray([1, 127, 127, 127, 127, 15, 0, 0])
    if k == 0: x[4] = 0
    if k == 1: x[4] = 255
    if k == 2: x[3] = 0
    if k == 3: x[3] = 255
    if 4 <= k < 14: x[5] |= 1 << (k - 4 + 4) & 255; x[6] = 1 << (k - 4 + 4) >> 8
    return bytes(x)
def twin(k):                    # an adapter for two: both sockets in turn
    x = bytearray([1 + (k & 1), 128, 128, 128, 128, 15, 0, 0]); j = k // 2
    if k < 0: pass
    elif j < 4: x[5] = (0, 4, 6, 2)[j]
    elif j < 8: x[5] |= 16 << (j - 4)
    elif j < 11: x[6] = 1 << (j - 8)
    return bytes(x)
def kbd(k):                     # arrow right, arrow down, arrow left ...
    return bytes([2, 0, 0, {0: 0x51, 2: 0x51, 4: 0x52}.get(k, 0), 0, 0, 0, 0, 0])
def mouse(k): return bytes([3, 0]) + (le(-20, -10) if k % 2 else le(-7, 3)) + b'\0'

ff = lambda s, p, *e, n=0: itf(n, 255, s, p, *e)
KINDS = {
  'x360': (dev(0x1234, 0x5678, 255), [ff(0x5d, 1, (0x81, 32), (1, 32)), ff(0x5d, 3, (0x82, 32), (2, 32), (0x83, 32), (3, 32), n=1), ff(0x5d, 2, (0x84, 32), n=2)], x360),
  'receiver': (dev(0x045e, 0x0719, 255), sum(([ff(0x5d, 0x81, (0x81 + 2*i, 32), (1 + 2*i, 32), n=2*i), ff(0x5d, 0x82, (0x82 + 2*i, 32), (2 + 2*i, 32), n=2*i+1)] for i in range(int(os.environ.get('CHANNELS', 4)))), []), x360),
  'gip': (dev(0x0e6f, 0x0165, 255), [ff(0x47, 0xd0, (0x81, 64), (1, 64)), ff(0x47, 0xd0, n=1)], gip),
  'xbox': (dev(0x045e, 0x0289), [itf(0, 0x58, 0x42, 0, (0x81, 32), (2, 32))], xbox),
  'ps3': (dev(0x054c, 0x0268), [itf(0, 3, 0, 0, (2, 64), (0x81, 64), hid=b'\5\1\x09\4\xa1\1\xa1\2\x85\1\xc0\xc0')], ps3),
  'ps4': (dev(0x054c, 0x09cc), [itf(0, 1, 1, 0), itf(1, 1, 2, 0), itf(2, 1, 2, 0), itf(3, 3, 0, 0, (0x84, 64), (3, 64), hid=MULTI)], ds),
  'ps5': (dev(0x054c, 0x0ce6), [itf(0, 1, 1, 0), itf(1, 1, 2, 0), itf(2, 1, 2, 0), itf(3, 3, 0, 0, (0x84, 64), (3, 64), hid=MULTI)], lambda k: ds(k, 1)),
  'switch': (dev(0x057e, 0x2009), [itf(0, 3, 0, 0, (0x81, 64), (1, 64), hid=MULTI)], switch),
  'multi': (dev(0x1234, 0x0001), [itf(0, 3, 0, 0, (0x81, 64), hid=MULTI)], multi),
  'dragon': (dev(0x0079, 0x0011), [itf(0, 3, 0, 0, (0x81, 8), hid=DRAGON)], dragon),
  'twin': (dev(0x2563, 0x0555), [itf(0, 3, 0, 0, (0x81, 64), hid=TWIN)], twin),
  'kbd': (dev(0x2341, 0x8036), [itf(0, 3, 0, 0, (0x81, 16), hid=KBD), itf(1, 3, 0, 0, (0x82, 8), hid=MEDIA)], kbd),
  'mouse': (dev(0x046d, 0xc077), [itf(0, 3, 1, 2, (0x81, 8), hid=MOUSE)], mouse),
}
path, kind = sys.argv[1:3]
DEV, itfs, report = KINDS[kind]
body = b''.join(i[0] for i in itfs)
CFG = struct.pack('<BBHBBBBB', 9, 2, 9 + len(body), len(itfs), 1, 0, 0x80, 250) + body
if os.path.exists(path): os.remove(path)
L = socket.socket(socket.AF_UNIX); L.bind(path); L.listen(1)
c, _ = L.accept()
def put(t, i, d): c.sendall(struct.pack('<III', t, len(d), i) + d)
put(0, 0, b'usbpad.py'.ljust(64, b'\0') + struct.pack('<I', 1 << 1 | 1 << 4))
def say(*a): print('%7.2f' % (time.time() - t0), *a, flush=True)
t0 = time.time(); buf = b''; started = 0; polls = {}; k = -3; due = 0
talked = kind not in ('gip', 'ps3', 'switch', 'receiver')               # these wait until they are spoken to
IN = itfs[3][1][4][0][0] if kind in ('ps4', 'ps5') else 0x82 if kind == 'kbd+' else next(e[0] for e in itfs[0][1][4] if e[0] & 128)
queue = []
CH = int(os.environ.get('CHANNEL', 3))                                  # of the receiver: 1, 3, 5, 7
while True:
    r = select.select([c], [], [], 0.02)[0]
    if r:
        d = c.recv(65536)
        if not d: break
        buf += d
    while len(buf) >= 12:
        t, n, i = struct.unpack('<III', buf[:12])
        if len(buf) < 12 + n: break
        p = buf[12:12 + n]; buf = buf[12 + n:]
        if t == 0:
            ty, iv, it_, mp = [255] * 32, [0] * 32, [0] * 32, [0] * 32
            ty[0] = ty[16] = 0; mp[0] = mp[16] = 64
            for _, (num, _c, _s, _p, eps, _h) in itfs:
                for a, m in eps: x = a & 15 | (16 if a & 128 else 0); ty[x] = 3; iv[x] = 4; it_[x] = num; mp[x] = m
            put(5, 0, bytes(ty + iv + it_) + struct.pack('<32H', *mp))
            z = [[q[1][f] for q in itfs] + [0] * (32 - len(itfs)) for f in range(4)]
            put(4, 0, struct.pack('<I', len(itfs)) + bytes(z[0] + z[1] + z[2] + z[3]))
            put(1, 0, struct.pack('<BBBBHHH', 1, DEV[4], 0, 0, *struct.unpack('<HH', DEV[8:12]), 0x100))
        elif t == 6: put(8, i, bytes([0, p[0]])); say('configuration', p[0])
        elif t == 7: put(8, i, bytes([0, 1]))
        elif t == 9: put(11, i, bytes([0, p[0], p[1]]))
        elif t == 10: put(11, i, bytes([0, p[0], 0]))
        elif t == 15: put(17, i, bytes([0, p[0]])); polls[p[0]] = 1; say('polls %02x' % p[0]); started = started or time.time() + 1
        elif t == 16: put(17, i, bytes([0, p[0]])); polls.pop(p[0], None)
        elif t == 100:
            ep, rq, rt, st, val, idx, ln = struct.unpack('<BBBBHHH', p[:10]); data = None
            if rt & 128:
                if rq == 6 and val >> 8 == 1: data = DEV
                elif rq == 6 and val >> 8 == 2: data = CFG
                elif rq == 6 and val >> 8 == 3: data = b'\4\3\x09\4' if not val & 255 else (lambda s: bytes([2 + 2 * len(s), 3]) + s.encode('utf-16le'))('Made up' if val & 255 == 1 else kind)
                elif rq == 6 and val >> 8 == 0x22: data = next((q[1][5] for q in itfs if q[1][0] == idx), None)
                elif rt == 0xa1 or rt == 0xc1: data = bytes(ln)
                say('control in %02x %02x %04x %04x %d' % (rt, rq, val, idx, ln), 'refused' if data is None else len(data[:ln]))
                if data is None: put(100, i, struct.pack('<BBBBHHH', ep, rq, rt, 4, val, idx, 0))
                else: data = data[:ln]; put(100, i, struct.pack('<BBBBHHH', ep, rq, rt, 0, val, idx, len(data)) + data)
            else:
                say('control out %02x %02x %04x %04x' % (rt, rq, val, idx), p[10:].hex())
                if kind == 'ps3' and val == 0x3f4 and p[10:12] == b'\x42\x0c': talked = True
                put(100, i, struct.pack('<BBBBHHH', ep, rq, rt, 0, val, idx, ln))
        elif t == 103:
            d = p[4:]; say('out %02x' % p[0], d.hex())
            put(103, i, struct.pack('<BBH', p[0], 0, len(d)))
            if kind == 'gip' and d[0] == 5 and d[3:5] == b'\1\0': talked = True
            if kind == 'receiver' and p[0] == CH and d[:4] == b'\x08\0\x0f\xc0': queue.append((0x80 | CH, b'\x08\x80' + bytes(27))); talked = True
            if kind == 'switch':
                if d[0] == 0x80 and d[1] in (2, 3): queue.append((IN, bytes([0x81, d[1]]) + bytes(62)))
                if d[0] == 1 and d[10:12] == b'\3\x30': talked = True
    now = time.time()
    if started and now > started and now >= due:
        due = now + (0.03 if kind == 'mouse' else 0.25)
        if queue: put(103, 0, (lambda e, d: struct.pack('<BBH', e, 0, len(d)) + d)(*queue.pop(0)))
        elif talked and k < (400 if kind == 'mouse' else 22):
            d = report(k); e = IN
            if kind == 'receiver': e = 0x80 | CH; d = b'\0\1\0\xf0' + d[:20] + bytes(5)
            put(103, 0, struct.pack('<BBH', e, 0, len(d)) + d); k += 1
            if kind == 'gip' and k == 11: d = bytes([7, 0x30, 2, 2, 0, 0x5b]); put(103, 0, struct.pack('<BBH', e, 0, len(d)) + d)
            if k == 22: say('done')
