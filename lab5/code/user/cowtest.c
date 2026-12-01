#include <ulib.h>
#include <stdio.h>
#include <error.h>

static volatile int shared = 7;
static const int read_only = 23;

int
main(void)
{
    int pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        assert(shared == 7);
        shared = 11;
        assert(shared == 11);
        exit(0);
    }
    assert(waitpid(pid, NULL) == 0);
    assert(shared == 7);
    shared = 13;

    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        assert(shared == 13);
        exit(0);
    }
    shared = 17;
    assert(waitpid(pid, NULL) == 0);
    assert(shared == 17);

    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        *(volatile int *)&read_only = 42;
        exit(1);
    }
    int code;
    assert(waitpid(pid, &code) == 0 && code == -E_KILLED);
    assert(*(volatile const int *)&read_only == 23);
    cprintf("cowtest pass.\n");
    return 0;
}
