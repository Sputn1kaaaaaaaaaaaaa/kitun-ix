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
    def __init__(self, iso, disks=(), mem="128M"):
        self.mon_path = os.path.join(tempfile.mkdtemp(prefix="kxtest"), "mon.sock")
        drive = []
        for i, d in enumerate(disks):
            drive += ["-drive", f"file={d},format=raw,if=ide,index={i},media=disk"]
        self.p = subprocess.Popen(
            ["qemu-system-i386", "-m", mem, "-cdrom", iso, "-boot", "d",
             "-display", "none", "-serial", "stdio", "-no-reboot",
             "-monitor", f"unix:{self.mon_path},server,nowait"] + drive,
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


def waiting(b):
    t = ANSI.sub("", b).rstrip()
    return t.endswith(("#", "$", ":"))


def fsck(img):
    r = subprocess.run(["e2fsck", "-fn", img], capture_output=True, text=True)
    return r.returncode == 0, r.stdout + r.stderr


def run_steps(vm, steps, prefix):
    """steps: (label, [lines to type], [must contain], [must not contain])"""
    failures = 0
    for label, lines, want, unwanted in steps:
        out = ""
        for line in lines:
            vm.send(line)
            time.sleep(0.3)
            vm.read_until(waiting, 60)
            time.sleep(0.2)
            out += ANSI.sub("", vm.buf)
        bad = [w for w in want if w not in out] + [u for u in unwanted if u in out]
        print(f"[{'ok  ' if not bad else 'FAIL'}] {prefix}: {label}")
        if bad:
            print("       expected/unexpected:", bad)
            print("       output:", out.strip().replace("\n", "\n               "))
        failures += bool(bad)
    return failures, len(steps)


def boot_login(disks, user, password=None, mem="128M"):
    vm = Vm(ISO, disks, mem)
    if not vm.read_until(lambda b: "login: " in b, 40):
        return vm, False
    vm.send(user)
    time.sleep(0.5)
    vm.read_until(waiting, 10)
    if password is not None:
        vm.send(password)
        vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith(("#", "$")), 10)
    return vm, True


def check(ok, label, detail=""):
    print(f"[{'ok  ' if ok else 'FAIL'}] {label}")
    if not ok and detail:
        print("       " + detail.strip().replace("\n", "\n       "))
    return 0 if ok else 1


def shell_tests():
    """Line editor, history, completion and variables (no disk)."""
    vm, ok = boot_login([], "root")
    if not ok:
        return check(False, "shell: boot", vm.log), 1
    LEFT, HOME, END, TAB, UP, CTRL_U = "\x1b[D", "\x01", "\x05", "\t", "\x1b[A", "\x15"
    steps = [
        ("variables", ["X=world; echo hello $X ${X}!"], ["hello world world!"], []),
        ("export + env", ["export GREETING=hi; env | grep GREETING"], ["GREETING=hi"], []),
        ("per-command assignment", ['FOO=bar env | grep FOO; echo "[$FOO]"'], ["FOO=bar\n[]"], []),
        ("single quotes don't expand", ["echo '$X'"], ["\n$X\n"], []),
        ("! before a closing quote is literal", ['echo "hi there!"'], ["\nhi there!\n"], ["event not found"]),
        ("tab completes a command", ["ec" + TAB + "tab-ok"], ["\ntab-ok\n"], []),
        ("tab completes a path", ["cat /etc/hostn" + TAB], ["\nkitunix\n"], []),
        ("tab lists choices", ["ls /proc/m" + TAB + TAB + CTRL_U], ["meminfo", "mounts"], []),
        ("cursor keys edit mid-line", ["echo abc" + LEFT + LEFT + "X"], ["\naXbc\n"], []),
        ("^A / ^E", ["cho xyz" + HOME + "e" + END + "!"], ["\nxyz!\n"], []),
        ("up arrow recalls history", [UP], ["\nxyz!\n"], []),
        ("!! repeats", ["echo again", "!!"], ["echo again\nagain\n"], []),
        ("history builtin", ["history 2"], ["  echo again\n", "  history 2"], []),
        ("^C cancels the line", ["echo nope\x03"], ["^C"], ["\nnope"]),
        ("aliases from /etc/profile", ["ll /etc/passwd; type ll"], ["-rw-r--r-- root", "aliased to 'ls -l'"], []),
        ("~ and $HOME", ["echo ~ $HOME $USER"], ["/root /root root"], []),
        ("cd -", ["cd /tmp; cd -"], ["\n/root\n"], []),
        ("which / type", ["which ls; type cd"], ["/bin/ls", "cd is a shell builtin"], []),
        ("history file", ["tail -1 ~/.sh_history"], ["tail -1 ~/.sh_history"], []),
        ("~/.shrc is sourced", ["echo 'alias hey=\"echo from-shrc\"' > ~/.shrc; sh -c 'echo $SHELL'; su root", "hey", "exit"],
         ["from-shrc"], []),
    ]
    f, n = run_steps(vm, steps, "shell")
    # more: stops after a screenful, space shows the next page, q quits
    vm.buf = ""
    vm.send("seq 1 100 | more")
    vm.read_until(lambda b: "--More--" in b, 10)
    first = ANSI.sub("", vm.buf)
    vm.buf = ""
    vm.p.stdin.write(b" "); vm.p.stdin.flush()
    vm.read_until(lambda b: "--More--" in b, 10)
    second = ANSI.sub("", vm.buf)
    vm.p.stdin.write(b"q"); vm.p.stdin.flush()
    vm.read_until(lambda b: ANSI.sub("", b).rstrip().endswith("#"), 10)
    f += check("\n24\n" in first and "\n25\n" not in first and "\n48\n" in second and "\n49\n" not in second,
               "shell: more pages through output", first + second)
    n += 1
    f += check("no hard disk" in vm.log, "shell: boot without a disk says changes are not saved")
    vm.send("poweroff")
    try:
        vm.p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        pass
    vm.close()
    return f, n + 1


# A C program that exercises the compiler and libc: printf formats, malloc/
# realloc, strings, file I/O, getenv, qsort with a callback, signed/unsigned
# arithmetic, struct copies, the password hash and the exit status.
CC_TEST_PROGRAM = [
    '#include <stdio.h>',
    '#include <stdlib.h>',
    '#include <string.h>',
    '#include <kitunix.h>',
    'struct pt { int x; char c; };',
    'static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }',
    'int main(int argc, char **argv) {',
    '  int v[5] = {5, 3, 9, 1, 7};',
    '  qsort(v, 5, sizeof v[0], cmp);',
    '  printf("sorted %d %d %d %d %d\\n", v[0], v[1], v[2], v[3], v[4]);',
    '  char *s = malloc(4); strcpy(s, "ab"); s = realloc(s, 100); strcat(s, "cdef");',
    '  printf("str %s %d %x [%-4s] [%3d]\\n", s, (int)strlen(s), 255, "x", 7);',
    '  FILE *f = fopen("/tmp/kcc.txt", "w"); fprintf(f, "line %d\\n", 7); fclose(f);',
    '  char buf[64]; f = fopen("/tmp/kcc.txt", "r"); fgets(buf, sizeof buf, f); fclose(f);',
    '  printf("file %s", buf);',
    '  printf("env %s\\n", getenv("HOME"));',
    '  unsigned u = 0xF0000000u; int i = -7; signed char sc = (signed char)200;',
    '  printf("math %u %d %d %u %d\\n", u >> 28, i / 2, i % 3, (unsigned)i / 2, sc);',
    '  struct pt p = {3, 0x7a}, q; q = p;',
    '  printf("struct %d %c\\n", q.x, q.c);',
    '  printf("hash %s\\n", kx_crypt("secret", "abc"));',
    '  return argc + 2;',
    '}',
]
CC_TEST_WANT = ["sorted 1 3 5 7 9", "str abcdef 6 ff [x   ] [  7]", "file line 7", "env /root",
                "math 15 -3 -1 2147483644 -56", "struct 3 z", "hash $5k$abc$", "status=3"]


def write_file_steps(path, lines):
    """Shell commands that write `lines` to `path` (single-quoted echo)."""
    cmds = []
    for i, line in enumerate(lines):
        assert "'" not in line and "!" not in line
        cmds.append(f"echo '{line}' {'>' if i == 0 else '>>'} {path}")
    return cmds


def cc_tests():
    """The C compiler: build programs and the C library inside the VM."""
    vm, ok = boot_login([], "root")
    if not ok:
        return check(False, "cc: boot", vm.log), 1
    hello = ['#include <stdio.h>', 'int main(void) { printf("hello from kcc\\n"); return 0; }']
    write_t = write_file_steps("/tmp/t.c", CC_TEST_PROGRAM)
    steps = [
        ("hello world", write_file_steps("/tmp/hello.c", hello) + ["cc -o /tmp/hello /tmp/hello.c && /tmp/hello"],
         ["\nhello from kcc\n"], ["error"]),
        ("a program using much of libc", write_t[:-1] + [write_t[-1] + "; cd /tmp; cc -o t t.c && ./t; echo status=$?"],
         CC_TEST_WANT, ["error"]),
        ("compile the C library from source", ["mkdir /tmp/lc; cd /tmp/lc; sh /usr/src/libc/build.sh; ar t libc.a"],
         ["done: crt0.o libc.a", "\nusers.o\n"], ["error"]),
        ("link against the freshly built libc", ["cc -nostdlib -o t2 crt0.o /tmp/t.c libc.a && ./t2; echo status=$?"],
         CC_TEST_WANT, ["error"]),
        ("-S, as and ld by hand", ["cc -S -o h.s /tmp/hello.c && as -o h.o h.s && ld -o h2 /usr/lib/crt0.o h.o /usr/lib/libc.a && ./h2"],
         ["\nhello from kcc\n"], ["error"]),
        ("-E and -D", ["echo 'VALUE NAME' > m.c; cc -E -DVALUE=42 -DNAME=x m.c"], ["\n42 x\n"], []),
        ("errors point at the line", ["echo 'int main(void) { return y; }' > bad.c; cc bad.c; echo status=$?"],
         ["bad.c:1: error: undefined variable 'y'", "status=1"], []),
    ]
    f, n = run_steps(vm, steps, "cc")
    # both libcs (built by gcc on the host, and by kcc in the VM) must agree
    vm.buf = ""
    vm.send("cd /tmp; ./t | grep hash > h1; lc/t2 | grep hash > h2; cat h1 h2; echo HASH-END")
    vm.read_until(lambda b: b.count("HASH-END") >= 2, 60)   # the echoed command, then the output
    hashes = [l for l in ANSI.sub("", vm.buf).splitlines() if l.startswith("hash $5k$")]
    f += check(len(hashes) == 2 and hashes[0] == hashes[1], "cc: same password hash from both C libraries", vm.buf)
    vm.send("poweroff")
    try:
        vm.p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        pass
    vm.close()
    return f, n + 1


def disk_tests():
    """Install to a blank disk, then check that everything survives reboots."""
    tmp = tempfile.mkdtemp(prefix="kxdisk")
    disk, disk2 = os.path.join(tmp, "hda.img"), os.path.join(tmp, "hdb.img")
    for d, size in ((disk, 64), (disk2, 16)):
        with open(d, "wb") as f:
            f.truncate(size << 20)
    fails = total = 0

    # boot 1: blank disk -> setup formats, installs and reboots (QEMU exits: -no-reboot)
    vm, ok = boot_login([disk], "root")
    fails += check(ok and "not formatted" in vm.log, "disk: blank disk is detected at boot", vm.log)
    vm.send("setup")
    vm.read_until(lambda b: "Type 'yes'" in b, 10)
    vm.send("yes")
    vm.read_until(lambda b: "Rebooting..." in b, 120)
    try:
        vm.p.wait(timeout=30)
        done = "Installed." in vm.buf
    except subprocess.TimeoutExpired:
        done = False
    fails += check(done, "disk: setup formats, installs and reboots", ANSI.sub("", vm.buf))
    vm.close()
    good, out = fsck(disk)
    fails += check(good, "disk: e2fsck after setup", out)
    total += 3

    # boot 2: root is on the disk; make changes
    vm, ok = boot_login([disk, disk2], "root")
    fails += check(ok and "root filesystem is ext2 on hda" in vm.log, "disk: boots with / on ext2", vm.log)
    steps = [
        ("df and mount show the disk", ["df /; mount"], ["/dev/hda", "ext2", "/dev/hda on / type ext2 (rw)"], []),
        ("useradd persists to disk", ["useradd -p pw2 eve"], ["created user 'eve'"], []),
        ("write files", ["echo keep-me > /persist; mkdir -p /srv/a/b; echo x > /srv/a/b/c; seq 1 50000 > /srv/big; wc -c /srv/big"],
         ["288894 /srv/big"], []),
        ("rename a directory", ["mv /srv/a /srv/z; ls /srv/z/b"], ["c"], []),
        ("rm -r on disk", ["mkdir -p /junk/d/e; echo 1 > /junk/d/f; rm -r /junk; ls / | grep -c junk"], ["\n0\n"], []),
        ("mv between /tmp (memory) and disk", ["echo t > /tmp/t1; mv /tmp/t1 /root/t1; cat /root/t1; ls /tmp; echo END"], ["\nt\nEND"], []),
        ("/bin comes from the CD (read-only)", ["touch /bin/x; mount | grep bin"], ["Read-only file system", "/bin type ramfs (ro)"], []),
        ("eve sets up her shell", ["su eve", "echo 'alias hi=\"echo hello-from-shrc\"' > ~/.shrc; echo mine > ~/f; echo eve-was-here",
                                    "exit"], ["eve-was-here"], []),
        ("format a second disk", ["mkfs.ext2 /dev/hdb"], ["Creating ext2 filesystem on /dev/hdb", "Done"], []),
        ("mount it, write, unmount", ["mkdir -p /mnt && mount /dev/hdb /mnt && echo on-hdb > /mnt/file && df /mnt && umount /mnt && ls /mnt; echo END"],
         ["/dev/hdb", "ext2", "/mnt\nEND"], []),
        ("mounted disk can't be written raw", ["mount /dev/hdb /mnt; cp /persist /dev/hdb; umount /mnt"],
         ["Device or resource busy"], []),
        ("mount refuses a non-ext2 device", ["mount /dev/null /mnt"], ["not a block device"], []),
        ("the C compiler works on the installed system",
         write_file_steps("/root/hi.c", ['#include <stdio.h>', 'int main(void) { puts("built-on-disk"); return 0; }']) +
         ["cc -o /usr/bin/hi /root/hi.c && hi; ls /usr/src/libc | grep -c users.c"], ["\nbuilt-on-disk\n1\n"], ["error"]),
    ]
    f, n = run_steps(vm, steps, "disk")
    fails += f
    total += n + 1
    vm.send("poweroff")
    try:
        vm.p.wait(timeout=15)
    except subprocess.TimeoutExpired:
        pass
    vm.close()
    for d in (disk, disk2):
        good, out = fsck(d)
        fails += check(good, f"disk: e2fsck {os.path.basename(d)} after changes", out)
        total += 1

    # boot 3: everything is still there, logged in as the new user (also: a small 32 MB machine)
    vm, ok = boot_login([disk, disk2], "eve", "pw2", mem="32M")
    fails += check(ok, "disk: eve logs in after reboot (32 MB RAM)", vm.log)
    steps = [
        ("files survived", ["cat /persist ~/f /srv/z/b/c; wc -c /srv/big"], ["keep-me\nmine\nx\n", "288894 /srv/big"], []),
        ("~/.shrc alias survived", ["hi"], ["hello-from-shrc"], []),
        ("history survived", ["history"], ["eve-was-here"], []),
        ("/tmp starts empty", ["ls -a /tmp; echo END"], ["echo END\nEND"], []),
        ("second disk still holds its file", ["su root", "", "mount -r /dev/hdb /mnt; cat /mnt/file; touch /mnt/nope; umount /mnt"],
         ["on-hdb", "Read-only file system"], []),
        ("/usr/bin exists for your own programs", ["cp /bin/echo /usr/bin/myecho && chmod 755 /usr/bin/myecho && myecho custom-prog"], ["\ncustom-prog\n"], []),
    ]
    f, n = run_steps(vm, steps, "disk")
    fails += f
    total += n + 1
    vm.send("echo last-write > /root/hard-stop")
    vm.read_until(waiting, 10)
    vm.p.kill()                     # pull the plug: no poweroff, no flush
    vm.p.wait()
    vm.close()
    good, out = fsck(disk)
    fails += check(good, "disk: e2fsck right after killing the VM (no shutdown)", out)
    total += 1
    vm, ok = boot_login([disk], "root")
    vm.send("cat /root/hard-stop")
    vm.read_until(waiting, 10)
    fails += check(ok and "\nlast-write" in ANSI.sub("", vm.buf), "disk: a write survives a hard stop", vm.buf)
    total += 1
    vm.send("poweroff")
    try:
        vm.p.wait(timeout=15)
    except subprocess.TimeoutExpired:
        pass
    vm.close()
    for d in (disk, disk2):
        good, out = fsck(d)
        fails += check(good, f"disk: e2fsck {os.path.basename(d)} at the end", out)
        total += 1
    for d in (disk, disk2):
        os.unlink(d)
    return fails, total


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
    f, n = run_steps(vm, USER_STEPS, "users")
    failures += f
    extra += n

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
    for fn in (shell_tests, cc_tests, disk_tests):
        f, n = fn()
        failures += f
        total += n
    print(f"\n{total - failures}/{total} checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
