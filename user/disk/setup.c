/* setup - install Kitun-ix onto the hard disk so changes survive a reboot.
 *
 * Formats /dev/hda as ext2, copies /etc, /root and /home (keeping modes and
 * owners) and creates the standard directories. Programs in /bin and /sbin
 * always come from the boot CD, so upgrading is just booting a newer ISO.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <kitunix.h>

#define TARGET "/tmp/.install"
static int errors;

static int copy_file(const char *src, const char *dst, struct stat *st)
{
    int in = open(src, O_RDONLY);
    if (in < 0) { fprintf(stderr, "setup: %s: %s\n", src, strerror(errno)); return -1; }
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0) { fprintf(stderr, "setup: %s: %s\n", dst, strerror(errno)); close(in); return -1; }
    static char buf[16384];
    int n, r = 0;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, n) != n) { fprintf(stderr, "setup: %s: %s\n", dst, strerror(errno)); r = -1; break; }
    close(in);
    close(out);
    chown(dst, st->st_uid, st->st_gid);
    chmod(dst, st->st_mode);
    return r;
}

static void copy_tree(const char *src, const char *dst)
{
    struct stat st;
    if (stat(src, &st) < 0) { fprintf(stderr, "setup: %s: %s\n", src, strerror(errno)); errors++; return; }
    if (!S_ISDIR(st.st_type)) {
        if (S_ISREG(st.st_type) && copy_file(src, dst, &st) < 0) errors++;
        return;
    }
    if (mkdir(dst, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "setup: %s: %s\n", dst, strerror(errno));
        errors++;
        return;
    }
    DIR *d = opendir(src);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char s[512], t[512];
            snprintf(s, sizeof s, "%s/%s", src, e->d_name);
            snprintf(t, sizeof t, "%s/%s", dst, e->d_name);
            copy_tree(s, t);
        }
        closedir(d);
    }
    chown(dst, st.st_uid, st.st_gid);
    chmod(dst, st.st_mode);
}

static void make_dir(const char *name, int mode)
{
    char p[128];
    snprintf(p, sizeof p, "%s/%s", TARGET, name);
    mkdir(p, mode);
    chown(p, 0, 0);
    chmod(p, mode);
}

static int run(char *const argv[])
{
    int pid = fork();
    if (pid == 0) { execv(argv[0], argv); _exit(127); }
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int main(int argc, char **argv)
{
    int yes = 0, noreboot = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-y")) yes = 1;
        else if (!strcmp(argv[i], "-n")) noreboot = 1;
        else { fprintf(stderr, "usage: setup [-y] [-n]\n  -y  don't ask for confirmation\n  -n  don't reboot afterwards\n"); return 1; }
    }
    if (geteuid() != 0) { fprintf(stderr, "setup: must be root\n"); return 1; }
    struct stat st;
    if (stat("/dev/hda", &st) < 0) {
        fprintf(stderr, "setup: no hard disk found. Add a disk to the VM (IDE/ATA) and boot again.\n");
        return 1;
    }
    struct kx_statfs fs;
    if (statfs("/", &fs) == 0 && !strcmp(fs.fstype, "ext2")) {
        fprintf(stderr, "setup: already installed - / is on %s\n", fs.source);
        return 1;
    }
    printf("This will ERASE the disk /dev/hda (%u MiB) and install Kitun-ix on it.\n", st.st_size >> 20);
    if (!yes) {
        printf("Type 'yes' to continue: ");
        fflush(stdout);
        char line[32];
        if (!fgets(line, sizeof line, stdin) || strcmp(line, "yes\n")) { printf("Aborted.\n"); return 1; }
    }

    char *mkfs[] = { "/bin/mkfs.ext2", "/dev/hda", NULL };
    if (run(mkfs) != 0) { fprintf(stderr, "setup: mkfs.ext2 failed\n"); return 1; }
    mkdir(TARGET, 0700);
    if (mount("/dev/hda", TARGET, 0) < 0) { fprintf(stderr, "setup: mount: %s\n", strerror(errno)); return 1; }

    printf("Copying files...\n");
    static const char *trees[] = { "etc", "root", "home", "usr" };
    for (unsigned i = 0; i < sizeof trees / sizeof trees[0]; i++) {
        char s[64], t[64];
        snprintf(s, sizeof s, "/%s", trees[i]);
        snprintf(t, sizeof t, "%s/%s", TARGET, trees[i]);
        copy_tree(s, t);
    }
    make_dir("bin", 0755);
    make_dir("sbin", 0755);
    make_dir("dev", 0755);
    make_dir("proc", 0555);
    make_dir("tmp", 01777);
    make_dir("mnt", 0755);
    make_dir("usr", 0755);
    make_dir("usr/bin", 0755);

    if (umount(TARGET) < 0) fprintf(stderr, "setup: umount: %s\n", strerror(errno));
    rmdir(TARGET);
    sync();
    if (errors) { fprintf(stderr, "setup: %d error(s) while copying\n", errors); return 1; }
    printf("Installed. From now on the root filesystem lives on /dev/hda.\n");
    if (noreboot) return 0;
    printf("Rebooting...\n");
    fflush(stdout);
    kx_reboot(RB_REBOOT);
    return 0;
}
