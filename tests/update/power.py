"""from Pi4000: the cases for run.sh. SPDX-License-Identifier: MIT"""
import warnings, time; warnings.simplefilter('ignore')
import hashlib, json, os, random, shutil, struct, subprocess, sys, zipfile
w, here, every = sys.argv[1], sys.argv[2], int(sys.argv[3])
random.seed(4)
major, minor = here.split('.')
new = '%s.%02d' % (major, int(minor) + 2); mid = '%s.%02d' % (major, int(minor) + 1)
def sh(*a, **k): return subprocess.run(a, check=True, capture_output=True, text=True, **k).stdout
def blob(n): return bytes(random.getrandbits(8) if i % 3 else 65 for i in range(n))

old = {'kernel8-rpi4.img': blob(81000), 'fixup4.dat': blob(66000), 'LICENCE.broadcom': blob(70000), 'COPYING.linux': blob(100000),
       'start4.elf': blob(9000), 'config.txt': b'mine\r\n', 'hdmi.txt': b'x', 'cmdline.txt': b'c', 'data/sys/bt/a.hcd': b'overlay one'}
neu = dict(old, **{'kernel8-rpi4.img': blob(66000), 'fixup4.dat': blob(120000), 'LICENCE.broadcom': blob(90000),
                   'data/sys/bt/a.hcd': b'overlay two!', 'data/sys/new/b.bin': b'brand new', 'new.dtb': blob(3000)})
tools_old = {'sys/bt/a.hcd': blob(5000), 'sys/wlan/same': b'same', 'hdd/mine.img': blob(30000)}
tools_new = {'sys/bt/a.hcd': blob(6000), 'sys/wlan/same': b'same', 'sys/bt/x/y/new.hcd': blob(700)}

def image(path):
    sh('truncate', '-s', '160M', path)
    with open(path, 'r+b') as f:                                          # the partition table
        f.seek(446)
        for a, n in ((2048, 131072), (133120, 190000)): f.write(struct.pack('<BBBBBBBBII', 0, 0, 0, 0, 12, 0, 0, 0, a, n))
        f.seek(510); f.write(b'\x55\xaa')
    sh('mkfs.fat', '-F', '32', '-s', '1', '--offset', '2048', path, '65536')
    sh('mkfs.fat', '-F', '32', '-s', '1', '--offset', '133120', path, '95000')
    for at, files in ((1048576, old), (133120 * 512, tools_old)):
        dirs = set()
        for n in list(files) + (['sys/x'] if files is tools_old else []):
            p = ''
            for d in n.split('/')[:-1]:
                p += '/' + d
                if p not in dirs: sh('mmd', '-i', '%s@@%d' % (path, at), '::' + p); dirs.add(p)
        for n, d in files.items():
            open(w + '/f', 'wb').write(d); sh('mcopy', '-o', '-i', '%s@@%d' % (path, at), w + '/f', '::/' + n)

def tree(path, at):
    d = w + '/tree'; shutil.rmtree(d, True); os.mkdir(d)
    sh('mcopy', '-s', '-n', '-i', '%s@@%d' % (path, at), '::*', d)
    return {os.path.relpath(os.path.join(r, f), d): open(os.path.join(r, f), 'rb').read() for r, _, fs in os.walk(d) for f in fs}
def boot(p): return tree(p, 1048576)
def data(p): return tree(p, 133120 * 512)
def fsck(path, at, size):                       # clusters nobody owns are allowed, two owners never
    with open(path, 'rb') as f, open(w + '/p', 'wb') as o: f.seek(at); o.write(f.read(size))
    r = subprocess.run(['fsck.fat', '-n', w + '/p'], capture_output=True, text=True).stdout.replace(w, '')   # the folder's random name may hold a 'Bad'
    assert 'share clusters' not in r and 'chain length is < ' not in r and 'Bad' not in r, r

def package(name, ini, boot_files=neu, tools=tools_new, extra=()):
    with zipfile.ZipFile(name, 'w', zipfile.ZIP_DEFLATED) as z:
        if ini: z.writestr('update.ini', ini)
        z.writestr('UPDATE.txt', 'hello')
        for n, d in boot_files.items(): z.writestr(n, d, zipfile.ZIP_STORED if n == 'new.dtb' else zipfile.ZIP_DEFLATED)
        for n, d in tools.items(): z.writestr('PIPSX/' + n, d)
        for n, d in extra: z.writestr(n, d)
def listing(name, pkg, v=new, body=None, digest=None, assets=True):
    d = open(pkg, 'rb').read()
    a = [{'name': 'PiPSX.v%s.zip' % v, 'size': 1, 'digest': None, 'browser_download_url': 'https://github.com/img'},
         {'name': 'Update.PiPSX.v%s.zip' % v, 'size': len(d), 'digest': 'sha256:' + (digest or hashlib.sha256(d).hexdigest()),
          'uploader': {'login': 'x', 'a': [1, {'b': None}]}, 'browser_download_url': 'https://github.com/zip'}]
    r = [{'tag_name': 'v9.99', 'draft': True, 'body': "## What's new\n- draft\n", 'assets': a},
         {'tag_name': 'v' + v, 'draft': False, 'prerelease': False, 'assets': a if assets else a[:1], 'body': body or
          "# Title\r\n\r\nintro\r\n\r\n## New\r\n\r\n**Better sound** (by **somebody**)\r\n- One `thing` \u2013 fixed ([more](https://x/y))\r\n- \u00c4pfel \U0001f3ae \u2192 ok\r\n\r\nNothing changes for others.\r\n\r\n**Coming from v1.85?** Pair again.\r\n\r\n## Update\r\n- not this\r\n"},
         {'tag_name': 'v' + mid, 'draft': False, 'prerelease': False, 'assets': [], 'body': "## What\u2019s new\n- Middle\n"},
         {'tag_name': 'v0.82-beta2', 'draft': False, 'prerelease': True, 'assets': [], 'body': "## What's new\n- beta\n"},
         {'tag_name': 'v' + here, 'draft': False, 'prerelease': False, 'assets': [], 'body': "## What's new\n- this one\n"}]
    json.dump(r, open(name, 'w'))
def run(img, lst, pkg, what='update', **env):
    r = subprocess.run([w + '/upd', img, lst, pkg, what], capture_output=True, text=True, env=dict(os.environ, **{k: str(v) for k, v in env.items()}))
    assert r.returncode in (0, 1, 99), r.stdout + r.stderr
    assert 'bar went back' not in r.stdout, r.stdout
    b = r.stdout.split('bar stood ')[1:]                     # and it never stands still for long (v1.96)
    assert not b or 'state 9' not in r.stdout or int(b[0].split()[0]) < 1000, r.stdout
    return r.returncode, '\n'.join(l for l in r.stdout.split('\n') if not l.startswith('[BM-FAT]'))
ini = 'version=%s\r\nfrom=%s\r\n' % (new, here)
Z, L, I, T = w + '/p.zip', w + '/l.json', w + '/good.img', w + '/t.img'
image(I); package(Z, ini, neu, tools_new, [('config.txt', 'NEVER'), ('PIPSX/hdd/mine.img', 'NEVER'), ('PIPSX/sys/pipsx.ini', 'NEVER')])
listing(L, Z)

# what is shown before
rc, o = run(I, L, Z, 'check')
print(o)
want = ['Vv' + new, 'HBetter sound (by somebody)', '-One thing - fixed (more)', '-Aepfel  -> ok', 'Vv' + mid, '-Middle']
assert rc == 0 and o.split('\n')[1:-1] == want, o

# all goes well; the connection breaks a few times
def is_new(img):
    b, d = boot(img), data(img)
    for n, c in neu.items(): assert b[n] == c, n
    for n, c in tools_new.items(): assert d[n] == c, n
    assert d['hdd/mine.img'] == tools_old['hdd/mine.img'] and 'sys/pipsx.ini' not in d
    assert not [n for n in b if n.startswith('update')] and not [n for n in d if n == 'sys/update.zip'], (list(b), list(d))
    fsck(img, 1048576, 65536 * 1024); fsck(img, 133120 * 512, 95000 * 1024)
    return b
def is_old(img, prev=False):
    b = boot(img)
    for n, c in old.items(): assert b[n] == c, n
    return b
shutil.copy(I, T); rc, o = run(T, L, Z, DROP=90000); assert rc == 0, o
print(o.strip()); total = int(o.split('writes ')[1].split()[0]); sw = [int(x) for x in o.split('swap ')[1].split()[:2]]
b = is_new(T)
for n in ('kernel8-rpi4.img', 'fixup4.dat', 'LICENCE.broadcom', 'data/sys/bt/a.hcd'): assert b['previous/' + n] == old[n]
assert 'previous/COPYING.linux' not in b and 'previous ' + here in o
# ... and back, and forth again
rc, o = run(T, L, Z, 'back'); assert rc == 0, o
b = is_old(T); assert b['previous/kernel8-rpi4.img'] == neu['kernel8-rpi4.img'] and 'previous ' + new in o; fsck(T, 1048576, 65536 * 1024)
rc, o = run(T, L, Z, 'back'); assert rc == 0, o; is_new(T)
rc, o = run(T, L, Z); assert rc == 0, o; is_new(T)                       # once more over itself
print('update, back and again: ok')

# what must not go through; the old version stays whole
def refused(why, state, error, n=None, **k):
    shutil.copy(I, T); rc, o = run(T, w + '/l2.json', w + '/p2.zip', 'update', **k)
    assert rc == 1 and 'state %d error %d' % (state, error) in o, (why, o)
    b = is_old(T); assert not [x for x in b if x.startswith('update/files')], why; fsck(T, 1048576, 65536 * 1024); print('refused:', why)
P2, L2 = w + '/p2.zip', w + '/l2.json'
shutil.copy(Z, P2); listing(L2, P2, digest='0' * 64); refused('another package than GitHub names', 5, 8)
package(P2, ini.replace(new, '9.98')); listing(L2, P2); refused('another version inside', 5, 8)
package(P2, None); listing(L2, P2); refused('no update.ini', 5, 8)
package(P2, ini, {k: v for k, v in neu.items() if k != 'kernel8-rpi4.img'}); listing(L2, P2); refused('a kernel is missing', 5, 8)
package(P2, ini, neu, tools_new, [('../evil', 'x')]); listing(L2, P2); refused('a path that leads out', 5, 8)
package(P2, ini.replace('from=' + here, 'from=' + mid)); listing(L2, P2); refused('needs a newer version first', 4, 0)
package(P2, ini + 'settings=reset\r\n'); listing(L2, P2); refused('settings lost, not said before', 3, 0)
listing(L2, P2, assets=False); refused('no package: full image', 4, 0)
d = bytearray(open(Z, 'rb').read()); d[40000] ^= 1; open(P2, 'wb').write(d); listing(L2, P2); refused('damaged inside', 5, 8)
open(P2, 'wb').write(open(Z, 'rb').read()[:-100]); listing(L2, P2); refused('cut off', 5, 8)
package(P2, ini, dict(neu, big=os.urandom(63 << 20))); listing(L2, P2); refused('does not fit', 5, 9)
open(L2, 'w').write('{"message":"rate limit"}'); refused('no list', 5, 4)
# without WLAN: the package lies on the drive PIPSX
def put(img, name, pkg): sh('mcopy', '-o', '-i', '%s@@%d' % (img, 133120 * 512), pkg, '::/' + name)
shutil.copy(I, T); rc, o = run(T, L, Z, 'check', OFFLINE=1); assert rc == 1 and 'state 5 error 1' in o, o
put(T, 'Update PiPSX v%s.zip' % here, Z); put(T, 'Update PiPSX v%s.zip.part' % new, Z)
rc, o = run(T, L, Z, 'check', OFFLINE=1); assert rc == 1 and 'state 5 error 1' in o, o          # this version, and half a copy: no
put(T, 'Update PiPSX v%s.zip' % new, Z); put(T, 'Update PiPSX v%s.zip' % mid, Z)
rc, o = run(T, L, Z, 'check', OFFLINE=1); assert rc == 0 and 'version ' + new in o and 'Update PiPSX v%s.zip' % new in o, o
rc, o = run(T, L, w + '/none', OFFLINE=1); assert rc == 0, o; is_new(T); print('without WLAN: ok')
rc, o = run(T, w + '/none', w + '/none', 'check'); assert rc == 0 and 'version ' + new in o, o; print('GitHub does not answer, the file is there: ok')
for why, d in (('damaged', bytes(b ^ (i == 40000) for i, b in enumerate(open(Z, 'rb').read()))), ('cut off', open(Z, 'rb').read()[:-3000])):
    shutil.copy(I, T); open(w + '/bad.zip', 'wb').write(d); put(T, 'Update PiPSX v%s.zip' % new, w + '/bad.zip')
    rc, o = run(T, L, Z, OFFLINE=1); assert rc == 1 and 'state 5 error 8' in o, (why, o); b = is_old(T); assert not [x for x in b if x.startswith('update/files')]; fsck(T, 1048576, 65536 * 1024); print('refused, copied by hand:', why)
print('list', os.path.getsize(L))
for cut in (10, 500, os.path.getsize(L) // 2, os.path.getsize(L) - 1): open(L2, 'w').write(open(L).read()[:cut]); refused('half a list', 5, 4)
package(P2, ini + 'settings=reset\r\n'); listing(L2, P2, body="## What's new\n- x\n<!-- pipsx-update: settings=reset -->")
shutil.copy(I, T); rc, o = run(T, L2, P2); assert rc == 0 and 'settings 1' in o, o; is_new(T); print('settings lost, said before: ok')

# the power goes
mixed = done = 0
def after_cut(img, back=False):
    """the card right after the cut, then the next start"""
    global mixed, done
    b = boot(img)
    for n in old:
        assert b.get(n) in (old[n], neu[n]), n                            # whole files, always
    m = {n for n in old if old[n] != neu[n] and b[n] == neu[n]}
    if m and len(m) < 4: mixed += 1
    rc, o = run(img, L, Z, 'boot'); assert rc == 0, o
    b = boot(img)
    k = {b[n] == neu[n] for n in old if old[n] != neu[n]}
    assert len(k) == 1, 'mixed after the next start'
    left = [n for n in list(b) + list(data(img)) if n.startswith('update') or n == 'sys/update.zip']; assert not left, left
    fsck(img, 1048576, 65536 * 1024); fsck(img, 133120 * 512, 95000 * 1024)
    done += k == ({False} if back else {True})
    rc, o = run(img, L, Z); assert rc == 0, o; is_new(img)                # and a new try works
at = sorted(set(range(0, total + 1, every)) | set(range(sw[0], sw[1])))   # the change itself: every single write
for n in at:
    shutil.copy(I, T); rc, o = run(T, L, Z, LIMIT=n)
    assert rc in (0, 99), o
    after_cut(T)
print('power cut at %d of %d writes: always whole; %d were in the middle of the change, %d finished by the next start' % (len(at), total, mixed, done))
if os.environ.get('DOUBLE'):                    # and it goes a second time, while the next start finishes the change
    C = w + '/c.img'; k = 0
    for n in range(sw[0], sw[1], 2):
        shutil.copy(I, C); run(C, L, Z, LIMIT=n)
        for m in range(0, 70, 3):
            shutil.copy(C, T); rc, o = run(T, L, Z, 'boot', LIMIT=m); k += 1
            after_cut(T)
            if rc != 99: break
    print('two power cuts, %d cases: always whole' % k)
G = w + '/new.img'; shutil.copy(I, G); run(G, L, Z); mixed = done = 0
shutil.copy(G, T); rc, o = run(T, L, Z, 'back'); total = int(o.split('writes ')[1].split()[0])
for n in range(0, total + 1, 1):
    shutil.copy(G, T); run(T, L, Z, 'back', LIMIT=n); after_cut(T, True)
print('going back, power cut at every place of %d: always whole; %d in the middle, %d finished by the next start' % (total, mixed, done))
print('PASS update')
