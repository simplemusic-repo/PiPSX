#!/usr/bin/env python3
"""Boot an image in QEMU (Pi 3B), type keys, take pictures.
   qemu-run.py image.img outdir [keep] step...
   step: a number = wait seconds, shot:NAME, or QEMU key names (f12, ret, ctrl-esc, a ...)"""
import os, shutil, socket, subprocess, sys, time
img, out, steps = sys.argv[1], sys.argv[2], sys.argv[3:]
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
os.makedirs(out, exist_ok=True)
sd, mon, log = out + '/sd.img', out + '/mon', out + '/serial.log'
if steps and steps[0] == 'keep': steps = steps[1:]
else:
    shutil.copy(img, sd); os.truncate(sd, int(os.environ.get('SDSIZE', 2)) << 30)
if os.path.exists(mon): os.remove(mon)
q = subprocess.Popen(['qemu-system-aarch64', '-M', os.environ.get('MACHINE', 'raspi3b'), '-kernel', os.environ.get('KERNEL', root + '/work/build/rpi3/kernel8.img'),
    '-drive', f'file={sd},if=sd,format=raw', '-serial', 'file:' + log, '-display', 'none', '-gdb', 'tcp::1234',
    '-monitor', f'unix:{mon},server,nowait', '-device', 'usb-kbd', "-append", "onepage=1 sounddev=none bluetooth=off wlan=off follow=off"])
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
    else: cmd('sendkey ' + st + ' 120')
cmd('quit'); q.wait(10)
print(open(log, errors='replace').read())
