/* passwd [USER] - change a password (installed set-user-ID root). */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <kitunix.h>

int main(int argc, char **argv)
{
    struct passwd *me = getpwuid(getuid());
    if (!me) { fprintf(stderr, "passwd: you don't exist\n"); return 1; }
    char user[32];
    strncpy(user, argc > 1 ? argv[1] : me->pw_name, sizeof user - 1);
    user[sizeof user - 1] = 0;
    if (!getpwnam(user)) { fprintf(stderr, "passwd: user '%s' does not exist\n", user); return 1; }
    if (getuid() != 0 && strcmp(user, me->pw_name)) {
        fprintf(stderr, "passwd: you may not change the password for %s\n", user);
        return 1;
    }
    printf("Changing password for %s.\n", user);
    char cur[128], p1[128], p2[128];
    if (getuid() != 0 && !kx_password_empty(user)) {
        kx_read_password("Current password: ", cur, sizeof cur);
        if (kx_check_password(user, cur) != 1) {
            sleep(1);
            fprintf(stderr, "passwd: Authentication token manipulation error\n");
            return 1;
        }
    }
    kx_read_password("New password: ", p1, sizeof p1);
    kx_read_password("Retype new password: ", p2, sizeof p2);
    if (strcmp(p1, p2)) { fprintf(stderr, "passwd: passwords do not match\n"); return 1; }
    if (!p1[0]) { fprintf(stderr, "passwd: empty password not allowed\n"); return 1; }
    if (kx_set_password(user, p1) < 0) { perror("passwd: /etc/shadow"); return 1; }
    printf("passwd: password updated successfully\n");
    return 0;
}
