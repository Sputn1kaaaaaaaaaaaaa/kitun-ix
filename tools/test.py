#!/usr/bin/env python3
"""Boot the Kitun-ix ISO headless in QEMU and drive the shell over COM1.

Each step sends a command line, waits for the next shell prompt, and checks
that the output contains (or doesn't contain) the expected text.
Usage: tools/test.py build/kitunix.iso
"""
import os
import re
import select
import socket
import subprocess
import tempfile
import sys
import time

ISO = sys.argv[1] if len(sys.argv) > 1 else "build/kitunix.iso"
PROMPT = "# "
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")

TESTS = [
    # (command, [must contain], [must not contain])
    ("uname -a", ["Kitun-ix kitunix 0.1.0"], []),
    ("echo hello world", ["hello world"], []),
    ("ls /bin", ["sh", "ls", "cat", "edit"], []),
    ("cat /etc/hostname", ["kitunix"], []),
    ("cat /root/hello.txt | wc", ["2      11      64"], []),
    ("cd /tmp && pwd", ["/tmp"], []),
    ("echo first > f.txt; echo second >> f.txt; cat f.txt", ["first\nsecond"], []),
    ("seq 1 100 | grep 7 | wc -l", ["19"], []),
    ("mkdir -p a/b/c && ls -1 a/b", ["c/"], []),
    ("cp f.txt a/b/c/ && cat a/b/c/f.txt", ["first"], []),
    ("mv f.txt g.txt && ls", ["g.txt"], ["f.txt"]),
    ("rm -r a && ls", ["g.txt"], ["a/"]),
    ("cat /nonexistent", ["No such file or directory"], []),
    ("nosuchcmd", ["command not found"], []),
    ("false || echo fallback", ["fallback"], []),
    ("true && echo chained", ["chained"], []),
    ("false; echo status=$?", ["status=1"], []),
    ("cat /proc/meminfo", ["MemTotal", "HeapUsed"], []),
    ("cat /proc/version", ["Kitun-ix version 0.1.0"], []),
    ("memtest heap 8", ["8 MiB allocated and verified OK"], []),
    ("memtest stack", ["recursion depth 4000 OK"], []),
    ("memtest kernel", ["segmentation fault"], ["still alive"]),
    ("memtest null", ["segmentation fault at 0x00000000"], []),
    ("memtest fork", ["parent: my copy = 100, children exit codes sum = 6"], []),
    ("sleep 5 &", ["["], []),
    ("ps", ["init", "sleep", "ps"], []),
    ("echo x | tee t1 > /dev/null; cat t1", ["x"], []),
    ("echo 'single $? quoted' \"double\"", ["single $? quoted double"], []),
    ("head -3 /etc/motd | tail -1", ["|"], []),
    ("date", ["UTC"], []),
    ("fetch", ["OS:", "Kitun-ix 0.1.0", "Memory:"], []),
    ("free", ["Mem:"], []),
    ("hexdump /etc/hostname", ["6b 69 74 75 6e 69 78 0a", "|kitunix.|"], []),
]


class Vm:
    def __init__(self, iso):
        self.mon_path = os.path.join(tempfile.mkdtemp(prefix="kxtest"), "mon.sock")
        self.p = subprocess.Popen(
            ["qemu-system-i386", "-m", "128M", "-cdrom", iso, "-boot", "d",
             "-display", "none", "-serial", "stdio", "-no-reboot",
             "-monitor", f"unix:{self.mon_path},server,nowait"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.buf = ""
        self.log = ""
        self.mon = None

    # ---- PS/2 keyboard input through the QEMU monitor ----
    KEYS = {" ": "spc", "|": "shift-backslash", "-": "minus", "/": "slash", ".": "dot",
            "\n": "ret", ">": "shift-dot", "_": "shift-minus"}

    def monitor(self, cmd):
        if self.mon is None:
            self.mon = socket.socket(socket.AF_UNIX)
            self.mon.connect(self.mon_path)
            self.mon.settimeout(0.05)
        self.mon.sendall(cmd.encode() + b"\n")
        try:
            while self.mon.recv(4096):
                pass
        except (socket.timeout, BlockingIOError):
            pass

    def key(self, name):
        self.monitor("sendkey " + name)
        time.sleep(0.08)

    def type_ps2(self, text):
        for ch in text:
            if ch in self.KEYS:
                self.key(self.KEYS[ch])
            elif ch.isupper():
                self.key("shift-" + ch.lower())
            else:
                self.key(ch)

    def read_until(self, pred, timeout):
        end = time.time() + timeout
        while time.time() < end:
            if pred(self.buf):
                return True
            r, _, _ = select.select([self.p.stdout], [], [], 0.1)
            if r:
                data = os.read(self.p.stdout.fileno(), 4096)
                if not data:
                    break
                text = data.decode("latin-1").replace("\r", "")
                self.buf += text
                self.log += text
        return pred(self.buf)

    def send(self, line):
        self.buf = ""
        for ch in line + "\r":   # type slowly enough for the UART FIFO
            self.p.stdin.write(ch.encode())
            self.p.stdin.flush()
            time.sleep(0.002)

    def close(self):
        try:
            self.p.kill()
        except Exception:
            pass


def main():
    vm = Vm(ISO)
    ok = vm.read_until(lambda b: "login: " in b, 30)
    if ok:
        vm.send("root")
        ok = vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith("#"), 10)
    if not ok:
        print("FAIL: no login prompt / root shell after boot\n" + vm.log)
        vm.close()
        return 1
    print("booted, logged in as root")
    failures = 0
    for cmd, want, unwanted in TESTS:
        vm.send(cmd)
        vm.read_until(lambda b: b.count(PROMPT) >= 1 and ANSI.sub("", b).rstrip().endswith("#"), 20)
        out = ANSI.sub("", vm.buf)
        body = out.split("\n", 1)[1] if "\n" in out else ""   # drop the echoed command
        bad = [w for w in want if w not in body] + [u for u in unwanted if u in body]
        status = "ok  " if not bad else "FAIL"
        print(f"[{status}] {cmd}")
        if bad:
            failures += 1
            print("       expected/unexpected:", bad)
            print("       output:", out.strip().replace("\n", "\n               "))
    # Ctrl-C must kill the foreground job and return to the prompt.
    vm.send("sleep 30")
    time.sleep(1.0)
    t0 = time.time()
    vm.p.stdin.write(b"\x03"); vm.p.stdin.flush()
    got = vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith("#"), 5)
    ok = got and "^C" in vm.buf and time.time() - t0 < 3
    print(f"[{'ok  ' if ok else 'FAIL'}] ^C interrupts 'sleep 30'")
    failures += not ok

    # Full-screen editor in raw tty mode: type text, save (^S), quit (^Q).
    vm.send("edit /tmp/note.txt")
    time.sleep(0.5)
    for chunk in [b"Kitun", b"\r", b"line two", b"\x1b[A", b"\x1b[F", b"-ix", b"\x13", b"\x11"]:
        vm.p.stdin.write(chunk); vm.p.stdin.flush(); time.sleep(0.2)
    vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith("#"), 5)
    vm.send("cat /tmp/note.txt")
    vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith("#"), 5)
    ok = "Kitun-ix\nline two" in vm.buf
    print(f"[{'ok  ' if ok else 'FAIL'}] edit: write and save a file")
    if not ok:
        print("       output:", ANSI.sub("", vm.buf))
    failures += not ok
    extra = 2

    # The same things through the emulated PS/2 keyboard (the VM-window path).
    def ps2_check(label, keys_fn, want):
        nonlocal failures, extra
        vm.buf = ""
        keys_fn()
        vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith("#") and want in ANSI.sub("", b), 8)
        ok = want in ANSI.sub("", vm.buf)
        print(f"[{'ok  ' if ok else 'FAIL'}] ps/2 keyboard: {label}")
        if not ok:
            print("       output:", ANSI.sub("", vm.buf))
        failures += not ok
        extra += 1

    ps2_check("echo Hi | wc -c", lambda: vm.type_ps2("echo Hi | wc -c\n"), "      3\n")
    ps2_check("backspace editing", lambda: (vm.type_ps2("echo abx"), vm.key("backspace"),
                                            vm.type_ps2("c\n")), "\nabc\n")

    def ctrl_c():
        vm.type_ps2("sleep 30\n")
        time.sleep(1)
        vm.key("ctrl-c")
    ps2_check("ctrl-c", ctrl_c, "^C")

    def kb_edit():
        vm.type_ps2("edit /tmp/kb.txt\n")
        time.sleep(0.5)
        vm.type_ps2("world")
        vm.key("home")
        vm.type_ps2("hello ")
        vm.key("end"); vm.key("ret"); vm.type_ps2("two"); vm.key("up"); vm.key("end")
        vm.type_ps2(".")
        vm.key("ctrl-s"); vm.key("ctrl-q")
        time.sleep(0.5)
        vm.type_ps2("cat /tmp/kb.txt\n")
    ps2_check("edit with arrows/home/end, ^S, ^Q", kb_edit, "hello world.\ntwo")

    # ---- users, logins and permissions ----
    def waiting(b):
        t = ANSI.sub("", b).rstrip()
        return t.endswith(("#", "$", ":"))

    USER_STEPS = [
        ("useradd bob", ["useradd -p s3cret bob"], ["created user 'bob' (uid 1000, gid 1000)"], []),
        ("useradd carol", ["useradd -p c4rol carol"], ["(uid 1001, gid 1001)"], []),
        ("home directories are private", ["ls -l /home"],
         ["drwx------ bob      bob", "drwx------ carol    carol"], []),
        ("su and passwd are set-user-ID root", ["ls -l /bin/su /bin/passwd"], ["-rwsr-xr-x root     root"], []),
        ("chmod + chown", ["touch /tmp/f && chmod 640 /tmp/f && chown bob:bob /tmp/f && ls -l /tmp/f"],
         ["-rw-r----- bob      bob"], []),
        ("root can su to bob without a password", ["su bob", "whoami; id"],
         ["bob\nuid=1000(bob) gid=1000(bob) groups=1000(bob)"], []),
        ("bob cannot read /etc/shadow", ["cat /etc/shadow"], ["Permission denied"], ["root:"]),
        ("bob cannot write to /etc", ["touch /etc/evil"], ["Permission denied"], []),
        ("bob cannot enter /root", ["ls /root"], ["Permission denied"], []),
        ("bob cannot kill init or power off", ["kill 1; poweroff"], ["Operation not permitted", "must be root"], []),
        ("bob writes in /tmp", ["echo hi > /tmp/bobfile && ls -l /tmp/bobfile"], ["bob      bob"], []),
        ("bob changes his password", ["passwd", "s3cret", "n3wpass", "n3wpass"],
         ["password updated successfully"], ["s3cret", "n3wpass"]),
        ("back to root", ["exit", "whoami"], ["root"], []),
        ("root sets its own password", ["passwd", "r00tpw", "r00tpw"], ["password updated successfully"], ["r00tpw"]),
        ("sticky /tmp: carol can't delete bob's file", ["su carol", "rm /tmp/bobfile"],
         ["Operation not permitted"], []),
        ("su with a wrong password fails", ["su", "wrong"], ["Authentication failure"], []),
        ("su with the right password", ["su", "r00tpw", "whoami"], ["root"], []),
        ("leave nested shells", ["exit", "exit", "whoami"], ["root"], []),
        ("logout, then a wrong password", ["exit", "bob", "badpass"], ["Login incorrect"], ["badpass"]),
        ("log in as bob", ["bob", "n3wpass", "pwd; whoami"], ["/home/bob\nbob"], []),
        ("userdel -r (via su to root)", ["su", "r00tpw", "userdel -r carol; grep -c carol /etc/passwd; ls /home"],
         ["deleted user 'carol' and its home directory", "\n0\n", "bob/"], ["carol/"]),
    ]
    for label, lines, want, unwanted in USER_STEPS:
        vm.buf = ""
        for line in lines:
            vm.send(line)
            time.sleep(0.3)
            vm.read_until(waiting, 15)
            time.sleep(0.2)
        out = ANSI.sub("", vm.buf)
        bad = [w for w in want if w not in out] + [u for u in unwanted if u in out]
        print(f"[{'ok  ' if not bad else 'FAIL'}] users: {label}")
        if bad:
            print("       expected/unexpected:", bad)
            print("       output:", out.strip().replace("\n", "\n               "))
        failures += bool(bad)
        extra += 1

    # Clean shutdown via ACPI.
    vm.send("poweroff")
    try:
        vm.p.wait(timeout=10)
        print("[ok  ] poweroff (QEMU exited)")
    except subprocess.TimeoutExpired:
        print("[FAIL] poweroff did not stop the VM")
        failures += 1
    vm.close()
    total = len(TESTS) + 1 + extra
    print(f"\n{total - failures}/{total} checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
