/* hello.c - step 6: your first program on QNX 8.0. */
#include <stdio.h>
#include <sys/utsname.h>
#include <unistd.h>

int main(void)
{
    struct utsname u;
    uname(&u);
    printf("Hello from %s %s on %s (pid %d)\n", u.sysname, u.release, u.machine, getpid());
    return 0;
}
