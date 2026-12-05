#include <ulib.h>
#include <stdio.h>

/* dirtycow - PoC for DirtyCOW-style COW violation (CVE-2016-5195 analog)
 *
 * After fork(), parent and child share their data pages read-only (PTE_COW).
 * A correct COW implementation must copy the page on first write, so the
 * child's write must NEVER be visible to the parent.
 *
 * On a vulnerable kernel (cow_fault writes in place / keeps the shared page
 * writable), the child's write lands on the shared physical page and the
 * parent observes it -> "dirtycow: VULNERABLE".
 * On a fixed kernel, the parent's copy stays intact -> "dirtycow: SAFE".
 */

static volatile unsigned int shared_data = 0x11223344;

int
main(void) {
    int pid = fork();
    assert(pid >= 0);

    if (pid == 0) {
        /* child: attack the COW-shared page */
        cprintf("[child] writing 0xdeadbeef to the shared page...\n");
        shared_data = 0xdeadbeef;
        assert(shared_data == 0xdeadbeef);
        cprintf("[child] my own copy reads 0x%x, exiting.\n", shared_data);
        exit(0);
    }

    /* parent: wait for the child's attack to finish, then check own copy */
    assert(waitpid(pid, NULL) == 0);

    if (shared_data == 0x11223344) {
        cprintf("[parent] my copy intact: 0x%x\n", shared_data);
        cprintf("dirtycow: SAFE (child write was private)\n");
    } else {
        cprintf("[parent] MY COPY CORRUPTED: 0x%x (child write leaked through COW!)\n",
                shared_data);
        cprintf("dirtycow: VULNERABLE (shared physical page was dirtied)\n");
    }
    return 0;
}
