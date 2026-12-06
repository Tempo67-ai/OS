#include <stdio.h>
#include <ulib.h>

static volatile int shared_value = 17;
static volatile int other_page __attribute__((aligned(4096)));

int main(void)
{
    int child = fork();
    assert(child >= 0);
    if (child == 0) {
        assert(shared_value == 17 && other_page == 0);
        shared_value = 41;
        other_page = 12;
        yield();
        assert(shared_value == 41 && other_page == 12);
        exit(37);
    }
    yield();
    assert(shared_value == 17 && other_page == 0);
    shared_value = 59;
    assert(waitpid(child, (int *)&other_page) == 0 && other_page == 37);
    assert(shared_value == 59);

    child = fork();
    assert(child >= 0);
    if (child == 0) {
        assert(shared_value == 59 && other_page == 37);
        int grandchild = fork();
        assert(grandchild >= 0);
        if (grandchild == 0) {
            shared_value = 71;
            assert(shared_value == 71);
            exit(43);
        }
        assert(waitpid(grandchild, (int *)&other_page) == 0 && other_page == 43);
        assert(shared_value == 59);
        exit(47);
    }
    assert(waitpid(child, (int *)&other_page) == 0 && other_page == 47);
    assert(shared_value == 59);
    shared_value = 97;
    assert(shared_value == 97);

    /* Keep a second address space sharing the destination of waitpid's copy. */
    int observer = fork();
    assert(observer >= 0);
    if (observer == 0) {
        for (int i = 0; i < 8; i++) {
            assert(other_page == 47);
            yield();
        }
        exit(53);
    }
    child = fork();
    assert(child >= 0);
    if (child == 0)
        exit(61);
    assert(waitpid(child, (int *)&other_page) == 0 && other_page == 61);
    int status;
    assert(waitpid(observer, &status) == 0 && status == 53);
    cprintf("cowtest pass.\n");
    return 0;
}
