#!/usr/bin/env python3
"""Boot Senja mini ISO kernel+initrd in QEMU and drive the serial console.

Usage: qemu-drive.py <kernel> <initrd> <data.img> <payload.img> <steps-file> <log>
steps-file: one shell command per line ('#' comments). Output transcript -> log.
Exit 0 if guest shell became ready and all steps were sent.
"""
import socket, subprocess, sys, time, os, signal

kernel, initrd, data, payload, steps_file, logpath = sys.argv[1:7]
sock = "/tmp/senja-serial.sock"
mon = "/tmp/senja-monitor.sock"
for p in (sock, mon):
    try: os.unlink(p)
    except FileNotFoundError: pass

cmd = [
    "qemu-system-x86_64", "-m", "2048", "-smp", "2",
    "-kernel", kernel,
]
if initrd != "-":
    cmd += ["-initrd", initrd]
cmd += [
    "-append", "console=ttyS0 panic=10",
    "-drive", f"file={data},format=raw,if=virtio",
    "-drive", f"file={payload},format=raw,if=virtio",
    "-vga", "std", "-display", "none",
    "-serial", f"unix:{sock},server=on,wait=off",
    "-monitor", f"unix:{mon},server=on,wait=off",
    "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
]
qemu = subprocess.Popen(cmd)

log = open(logpath, "ab", buffering=0)
def seen(data: bytes) -> None:
    log.write(data)

s = None
deadline = time.time() + 180
while time.time() < deadline:
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.connect(sock); break
    except OSError:
        time.sleep(0.5)
if s is None:
    print("serial socket never appeared"); qemu.kill(); sys.exit(2)
s.settimeout(0.5)
buf = b""

def pump(seconds):
    global buf
    end = time.time() + seconds
    while time.time() < end:
        try:
            chunk = s.recv(65536)
            if chunk:
                seen(chunk); buf += chunk; end = time.time() + 1.0
        except socket.timeout:
            pass

def wait_for(token: bytes, timeout=300):
    global buf
    end = time.time() + timeout
    while token not in buf:
        if time.time() > end:
            raise TimeoutError(f"token {token!r} not seen; tail={buf[-2000:]!r}")
        pump(1.0)
    buf = buf.split(token, 1)[1]

def run(cmd: str):
    marker = f"__DONE_{abs(hash(cmd)) % 999999}__"
    data = f"{cmd}\necho {marker}\n".encode()
    for i in range(0, len(data), 1):  # pace writes: 8250 FIFO drops chars at full speed
        s.sendall(data[i:i+1]); time.sleep(0.06)
    wait_for(marker.encode(), timeout=600)
    pump(0.3)

cmds = [l.rstrip("\n") for l in open(steps_file) if l.strip() and not l.strip().startswith("#")]
try:
    wait_for(b"GUEST-SCRIPT-DONE", timeout=1200)   # rcS hook runs guest-run.sh from SENJA_DATA
    pump(2.0)
    print("DONE")
finally:
    seen(b"\n=== driver exit ===\n")
    try:
        m = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); m.connect(mon)
        m.sendall(b"screendump /tmp/senja-screen.ppm\n"); time.sleep(1)
    except OSError:
        pass
    qemu.send_signal(signal.SIGTERM)
    try: qemu.wait(timeout=10)
    except subprocess.TimeoutExpired: qemu.kill()
