#!/usr/bin/env python3
"""Boot an image in QEMU (Pi 3B), type keys, take pictures.
   qemu-run.py image.img outdir [keep] step...
   step: a number = wait seconds, shot:NAME, mouse:DX,DY[,WHEEL], click:BUTTONS, mon:COMMAND, or QEMU key names (f12, ret, ctrl-esc, a ...)
   environment: DEVICES = more USB devices, separated by blanks (usb-mouse), or PAD = KIND: a controller made up by tests/usbpad.py"""
import os, shutil, socket, subprocess, sys, time
img, out, steps = sys.argv[1], sys.argv[2], sys.argv[3:]
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
os.makedirs(out, exist_ok=True)
sd, mon, log = out + '/sd.img', out + '/mon', out + '/serial.log'
if steps and steps[0] == 'keep': steps = steps[1:]
else:
    shutil.copy(img, sd); os.truncate(sd, int(os.environ.get('SDSIZE', 2)) << 30)
if os.path.exists(mon): os.remove(mon)
extra = sum((['-device', d] for d in os.environ.get('DEVICES', 'usb-kbd').split()), [])
pad = None
if os.environ.get('PAD'):
    sock = out + '/usb'
    if os.path.exists(sock): os.remove(sock)
    pad = subprocess.Popen([sys.executable, root + '/tests/usbpad.py', sock, os.environ['PAD']], stdout=open(out + '/pad.log', 'w'), stderr=subprocess.STDOUT)
    while not os.path.exists(sock): time.sleep(0.1)
    extra += ['-chardev', f'socket,id=pad,path={sock}', '-device', 'usb-redir,chardev=pad,id=pad']
q = subprocess.Popen(['qemu-system-aarch64', '-M', os.environ.get('MACHINE', 'raspi3b'), '-kernel', os.environ.get('KERNEL', root + '/work/build/rpi3/kernel8.img'),
    '-drive', f'file={sd},if=sd,format=raw', '-serial', 'file:' + log, '-display', 'none', '-gdb', 'tcp::1234',
    '-monitor', f'unix:{mon},server,nowait', *extra, "-append", "onepage=1 sounddev=none bluetooth=off wlan=off follow=off"])
for _ in range(50):
    if os.path.exists(mon): break
    time.sleep(0.1)
s = socket.socket(socket.AF_UNIX); s.connect(mon)
def cmd(c): s.send(c.encode() + b'\n'); time.sleep(0.3)
for st in steps:
    try: time.sleep(float(st)); continue
    except ValueError: pass
    if st == 'where':        # where are the cores?
        subprocess.run(['gdb-multiarch', '-batch', '-ex', 'target remote :1234', '-ex', 'thread apply all bt 12', *sum((['-ex', x] for x in os.environ.get('GDB', '').split(';') if x), []), '-ex', 'detach', root + '/work/build/rpi3/kernel8.elf'])
    elif st.startswith('shot:'): cmd(f'screendump {out}/{st[5:]}.ppm'); time.sleep(0.5)
    elif st.startswith('mouse:'): cmd('mouse_move ' + st[6:].replace(',', ' '))
    elif st.startswith('click:'): cmd('mouse_button ' + st[6:]); cmd('mouse_button 0')
    elif st.startswith('mon:'): cmd(st[4:])
    else: cmd('sendkey ' + st + ' 120')
cmd('quit'); q.wait(10)
if pad: pad.kill()
print(open(log, errors='replace').read())
