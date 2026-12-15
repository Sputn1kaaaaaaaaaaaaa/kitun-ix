/* mount [-r] DEVICE DIR   - mount an ext2 disk;  mount  - list mounts
 * umount DIR              - unmount it */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>

int main(int argc, char **argv)
{
    const char *n = strrchr(argv[0], '/');
    n = n ? n + 1 : argv[0];
    if (!strcmp(n, "umount")) {
        if (argc != 2) { fprintf(stderr, "usage: umount DIR\n"); return 1; }
        if (umount(argv[1]) < 0) { fprintf(stderr, "umount: %s: %s\n", argv[1], strerror(errno)); return 1; }
        return 0;
    }
    int flags = 0, i = 1;
    if (i < argc && !strcmp(argv[i], "-r")) { flags = MNT_RDONLY; i++; }
    if (argc - i == 0) {
        FILE *f = fopen("/proc/mounts", "r");
        if (!f) { perror("mount"); return 1; }
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char *src = strtok(line, " \n"), *mnt = strtok(NULL, " \n"), *type = strtok(NULL, " \n"), *opt = strtok(NULL, " \n");
            if (src && mnt && type && opt) printf("%s on %s type %s (%s)\n", src, mnt, type, opt);
        }
        fclose(f);
        return 0;
    }
    if (argc - i != 2) { fprintf(stderr, "usage: mount [-r] DEVICE DIR\n"); return 1; }
    if (mount(argv[i], argv[i + 1], flags) < 0) {
        int e = errno;
        fprintf(stderr, "mount: %s: %s\n", argv[i],
                e == EINVAL ? "not an ext2 filesystem (format it with mkfs.ext2)" :
                e == ENOTTY ? "not a block device" : strerror(e));
        return 1;
    }
    return 0;
}
