#include <stdio.h>
#include <time.h>
int main(void)
{
    time_t t = time(NULL);
    char buf[64];
    strftime_simple(buf, sizeof buf, gmtime(&t));
    printf("%s\n", buf);
    return 0;
}
