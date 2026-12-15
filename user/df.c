/* df - show free space on mounted filesystems */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

static void show(const char *mnt)
{
    struct kx_statfs st;
    if (statfs(mnt, &st) < 0) return;
    unsigned kb = st.bsize / 1024 ? st.bsize / 1024 : 1;
    unsigned total = st.blocks * kb, avail = st.bfree * kb;
    unsigned pct = total ? (total - avail) * 100 / total : 0;
    printf("%-12s %-6s %9u %9u %9u %3u%% %s\n", st.source, st.fstype, total, total - avail, avail, pct, mnt);
}

int main(int argc, char **argv)
{
    printf("%-12s %-6s %9s %9s %9s %4s %s\n", "Filesystem", "Type", "1K-blocks", "Used", "Avail", "Use%", "Mounted on");
    if (argc > 1) { for (int i = 1; i < argc; i++) show(argv[i]); return 0; }
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) { perror("df: /proc/mounts"); return 1; }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *src = strtok(line, " \n"), *mnt = strtok(NULL, " \n"), *type = strtok(NULL, " \n");
        if (!src || !mnt || !type) continue;
        if (!strcmp(type, "proc") || !strcmp(type, "devfs")) continue;
        show(mnt);
    }
    fclose(f);
    return 0;
}
