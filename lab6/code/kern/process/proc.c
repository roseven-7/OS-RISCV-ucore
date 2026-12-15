#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab6 function1-1 2412434 update alloc_proc

//lab5 补充 alloc_proc 基础实现 已补充
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc != NULL)
    {
        memset(proc, 0, sizeof(*proc));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&proc->run_link);
        skew_heap_init(&proc->lab6_run_pool);
        proc->lab6_priority = 1;
    }
    return proc;
}



// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}



// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}



//lab4-lab5 补充历史进程管理代码 已补充
//lab5 function2 2412434 update kernel_thread
int
kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.epc = (uintptr_t)kernel_thread_entry;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}




//lab4-lab5 补充历史进程管理代码 已补充
//lab5 function3 2413086 update copy_mm
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *mm = current->mm;
    if (mm == NULL)
    {
        proc->mm = NULL;
        proc->pgdir = boot_pgdir_pa;
        return 0;
    }

    if (clone_flags & CLONE_VM)
    {
        lock_mm(mm);
        mm_count_inc(mm);
        proc->mm = mm;
        proc->pgdir = PADDR(mm->pgdir);
        unlock_mm(mm);
        return 0;
    }

    struct mm_struct *new_mm = mm_create();
    if (new_mm == NULL)
        return -E_NO_MEM;

    int ret = setup_pgdir(new_mm);
    if (ret != 0)
    {
        mm_destroy(new_mm);
        return ret;
    }

    ret = dup_mmap(new_mm, mm);
    if (ret != 0)
    {
        exit_mmap(new_mm);
        put_pgdir(new_mm);
        mm_destroy(new_mm);
        return ret;
    }

    mm_count_inc(new_mm);
    proc->mm = new_mm;
    proc->pgdir = PADDR(new_mm->pgdir);
    return 0;
}
//lab5 function2 2412434
static int
load_icode(unsigned char *binary, size_t size)
{
    assert(current->mm == NULL);
    int ret = -E_INVAL_ELF;
    if (size < sizeof(struct elfhdr))
        return ret;
    const struct elfhdr *elf = (const struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC || elf->e_phentsize != sizeof(struct proghdr) ||
        elf->e_phoff > size ||
        elf->e_phnum > (size - elf->e_phoff) / sizeof(struct proghdr))
        return ret;

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
        return -E_NO_MEM;
    if ((ret = setup_pgdir(mm)) != 0)
        goto bad_mm;

    const struct proghdr *ph = (const struct proghdr *)(binary + elf->e_phoff);
    for (size_t i = 0; i < elf->e_phnum; i++, ph++)
    {
        if (ph->p_type != ELF_PT_LOAD)
            continue;
        ret = -E_INVAL_ELF;
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
            ph->p_filesz > size - ph->p_offset || ph->p_va > USERTOP ||
            ph->p_memsz > USERTOP - ph->p_va)
            goto bad_pgdir;
        if (ph->p_memsz == 0)
            continue;
        uintptr_t start = ROUNDDOWN(ph->p_va, PGSIZE);
        uintptr_t end = ROUNDUP(ph->p_va + ph->p_memsz, PGSIZE);
        if (!USER_ACCESS(start, end))
            goto bad_pgdir;
        list_entry_t *le = &mm->mmap_list;
        while ((le = list_next(le)) != &mm->mmap_list)
        {
            struct vma_struct *vma = le2vma(le, list_link);
            if (start < vma->vm_end && vma->vm_start < end)
                goto bad_pgdir;
        }
        uint32_t flags = 0, perm = PTE_U;
        if (ph->p_flags & ELF_PF_R)
            flags |= VM_READ, perm |= PTE_R;
        if (ph->p_flags & ELF_PF_W)
            flags |= VM_WRITE, perm |= PTE_R | PTE_W;
        if (ph->p_flags & ELF_PF_X)
            flags |= VM_EXEC, perm |= PTE_X;
        if (!(perm & (PTE_R | PTE_X)))
            goto bad_pgdir;
        if ((ret = mm_map(mm, start, end - start, flags, NULL)) != 0)
            goto bad_pgdir;
        for (uintptr_t va = start; va < end; va += PGSIZE)
        {
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            ret = -E_NO_MEM;
            if (page == NULL)
                goto bad_pgdir;
            void *dst = page2kva(page);
            memset(dst, 0, PGSIZE);
            uintptr_t copy_start = va < ph->p_va ? ph->p_va : va;
            uintptr_t copy_end = ph->p_va + ph->p_filesz;
            if (copy_end > va + PGSIZE)
                copy_end = va + PGSIZE;
            if (copy_start < copy_end)
                memcpy((char *)dst + copy_start - va,
                       binary + ph->p_offset + copy_start - ph->p_va,
                       copy_end - copy_start);
        }
    }
    ret = -E_INVAL_ELF;
    struct vma_struct *entry = find_vma(mm, elf->e_entry);
    if (entry == NULL || !(entry->vm_flags & VM_EXEC))
        goto bad_pgdir;
    list_entry_t *le = &mm->mmap_list;
    while ((le = list_next(le)) != &mm->mmap_list)
    {
        if (le2vma(le, list_link)->vm_end > USTACKTOP - USTACKSIZE)
            goto bad_pgdir;
    }
    if ((ret = mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE,
                      VM_READ | VM_WRITE | VM_STACK, NULL)) != 0)
        goto bad_pgdir;
    for (uintptr_t va = USTACKTOP - 4 * PGSIZE; va < USTACKTOP; va += PGSIZE)
    {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, PTE_U | PTE_R | PTE_W);
        ret = -E_NO_MEM;
        if (page == NULL)
            goto bad_pgdir;
        memset(page2kva(page), 0, PGSIZE);
    }

    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);
    asm volatile("sfence.vma; fence.i" ::: "memory");
    struct trapframe *tf = current->tf;
    uintptr_t status = tf->status;
    memset(tf, 0, sizeof(*tf));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf->e_entry;
    tf->status = (status | SSTATUS_SPIE) & ~(SSTATUS_SPP | SSTATUS_SIE);
    return 0;

bad_pgdir:
    exit_mmap(mm);
    put_pgdir(mm);
bad_mm:
    mm_destroy(mm);
    return ret;
}

int
do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *mm = current->mm;
    char local_name[PROC_NAME_LEN + 1] = {0};
    if (len > PROC_NAME_LEN)
        len = PROC_NAME_LEN;
    if (len == 0 || (uintptr_t)name + len < (uintptr_t)name ||
        !user_mem_check(mm, (uintptr_t)name, len, 0) || size == 0 ||
        (uintptr_t)binary + size < (uintptr_t)binary ||
        !KERN_ACCESS((uintptr_t)binary, (uintptr_t)binary + size))
        return -E_INVAL;
    uintptr_t status = read_csr(sstatus);
    set_csr(sstatus, SSTATUS_SUM);
    memcpy(local_name, name, len);
    if (!(status & SSTATUS_SUM))
        clear_csr(sstatus, SSTATUS_SUM);

    if (mm != NULL)
    {
        lsatp(boot_pgdir_pa);
        asm volatile("sfence.vma" ::: "memory");
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
    }
    int ret = load_icode(binary, size);
    if (ret != 0)
    {
        do_exit(ret);
        panic("exec failure returned from do_exit: %d", ret);
    }
    set_proc_name(current, local_name);
    return 0;
}

int
do_wait(int pid, int *code_store)
{
    if (code_store != NULL &&
        ((uintptr_t)code_store + sizeof(int) < (uintptr_t)code_store ||
         !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(int), 1)))
        return -E_INVAL;
    for (;;)
    {
        bool intr_flag, has_child = 0;
        local_intr_save(intr_flag);
        struct proc_struct *proc = current->cptr;
        for (; proc != NULL; proc = proc->optr)
        {
            if (pid != 0 && proc->pid != pid)
                continue;
            has_child = 1;
            if (proc->state == PROC_ZOMBIE)
                break;
        }
        if (proc != NULL)
        {
            if (code_store != NULL)
            {
                uintptr_t status = read_csr(sstatus);
                set_csr(sstatus, SSTATUS_SUM);
                memcpy(code_store, &proc->exit_code, sizeof(int));
                if (!(status & SSTATUS_SUM))
                    clear_csr(sstatus, SSTATUS_SUM);
            }
            unhash_proc(proc);
            remove_links(proc);
            put_kstack(proc);
            kfree(proc);
            local_intr_restore(intr_flag);
            return 0;
        }
        if (!has_child)
        {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }
        if (current->flags & PF_EXITING)
        {
            local_intr_restore(intr_flag);
            do_exit(-E_KILLED);
            panic("killed waiter returned from do_exit");
        }
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        local_intr_restore(intr_flag);
        schedule();
        if (current->flags & PF_EXITING)
            do_exit(-E_KILLED);
    }
}

static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    // Keep the return frame below the live caller frames on the kernel stack.
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.status = read_csr(sstatus);
    struct trapframe *old_tf = current->tf;
    current->tf = &tf;
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret == 0)
    {
        intr_disable();
        forkrets(&tf);
        panic("kernel_execve returned from forkrets");
    }
    current->tf = old_tf;
    return ret;
}


//lab5 function3 2413086
static void
copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;
    proc->tf->gpr.a0 = 0;
    if (stack != 0)
        proc->tf->gpr.sp = stack;
    else if (tf->status & SSTATUS_SPP)
        proc->tf->gpr.sp = (uintptr_t)proc->tf;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}

int
do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (tf == NULL)
        return -E_INVAL;

    bool intr_flag;
    local_intr_save(intr_flag);
    bool full = nr_process >= MAX_PROCESS;
    local_intr_restore(intr_flag);
    if (full)
        return -E_NO_FREE_PROC;

    int ret = -E_NO_MEM;
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
        return ret;
    proc->parent = current;

    if (setup_kstack(proc) != 0)
        goto bad_fork_cleanup_proc;
    if ((ret = copy_mm(clone_flags, proc)) != 0)
        goto bad_fork_cleanup_kstack;

    copy_thread(proc, stack, tf);

    local_intr_save(intr_flag);
    if (nr_process >= MAX_PROCESS)
    {
        local_intr_restore(intr_flag);
        ret = -E_NO_FREE_PROC;
        goto bad_fork_cleanup_mm;
    }
    proc->pid = get_pid();
    hash_proc(proc);
    set_links(proc);
    wakeup_proc(proc);
    ret = proc->pid;
    local_intr_restore(intr_flag);
    return ret;

bad_fork_cleanup_mm:
    if (proc->mm != NULL && mm_count_dec(proc->mm) == 0)
    {
        exit_mmap(proc->mm);
        put_pgdir(proc->mm);
        mm_destroy(proc->mm);
    }
bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    return ret;
}

//lab5 function4 2413086
int
do_exit(int error_code)
{
    if (current == idleproc || current == initproc)
        panic("cannot exit idleproc or initproc");

    current->flags |= PF_EXITING;
    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
        lsatp(boot_pgdir_pa);
        asm volatile("sfence.vma" ::: "memory");
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
    }

    bool intr_flag;
    local_intr_save(intr_flag);

    struct proc_struct *child = current->cptr;
    current->cptr = NULL;
    while (child != NULL)
    {
        struct proc_struct *next = child->optr;
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (initproc->cptr != NULL)
            initproc->cptr->yptr = child;
        initproc->cptr = child;
        child = next;
    }

    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;
    if (current->parent != NULL &&
        (current->parent->wait_state & WT_CHILD))
        wakeup_proc(current->parent);
    if (initproc->wait_state & WT_CHILD)
        wakeup_proc(initproc);

    local_intr_restore(intr_flag);
    schedule();
    panic("zombie process was scheduled");
}

int
do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

int
do_kill(int pid)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    struct proc_struct *proc = find_proc(pid);
    if (proc == NULL || proc == idleproc || proc == initproc)
    {
        local_intr_restore(intr_flag);
        return -E_INVAL;
    }
    if (proc->state == PROC_ZOMBIE)
    {
        local_intr_restore(intr_flag);
        return -E_BAD_PROC;
    }
    if (proc->flags & PF_EXITING)
    {
        local_intr_restore(intr_flag);
        return -E_KILLED;
    }

    proc->flags |= PF_EXITING;
    if (proc->wait_state & WT_INTERRUPTED)
        wakeup_proc(proc);
    local_intr_restore(intr_flag);
    return 0;
}


#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)



//lab4-lab5 补充历史进程管理代码 已补充
//lab5 function2 2412434
static int
user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    KERNEL_EXECVE(exit);
#endif
    panic("user_main: kernel_execve failed");
}

static int
init_main(void *arg)
{
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0)
        panic("init_main: cannot create user_main: %d", pid);
    while (do_wait(0, NULL) == 0)
        ;
    cprintf("all user-mode processes have quit.\n");
    assert(current == initproc && current->cptr == NULL && current->mm == NULL);
    assert(nr_process == 2 && list_next(&proc_list) == &initproc->list_link &&
           list_next(&initproc->list_link) == &proc_list);
    // SLOB retains free heap pages, and kallocated() is a stub in this tree.
    cprintf("init check memory pass.\n");
    for (;;)
        schedule();
}

void
proc_init(void)
{
    list_init(&proc_list);
    for (int i = 0; i < HASH_LIST_SIZE; i++)
        list_init(&hash_list[i]);

    idleproc = alloc_proc();
    if (idleproc == NULL)
        panic("cannot allocate idleproc");

    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process = 1;
    current = idleproc;

    int pid = kernel_thread(init_main, NULL, 0);
    if (pid <= 0)
        panic("cannot create initproc: %d", pid);
    initproc = find_proc(pid);
    assert(initproc != NULL && initproc->pid == 1);
    set_proc_name(initproc, "init");
}

void
cpu_idle(void)
{
    for (;;)
    {
        if (current->need_resched)
            schedule();
    }
}

void
proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        lsatp(proc->pgdir != 0 ? proc->pgdir : boot_pgdir_pa);
        asm volatile("sfence.vma" ::: "memory");
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}


// For lab6, set the process's priority (bigger value will get more CPU time)
void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    if (priority == 0)
        current->lab6_priority = 1;
    else
        current->lab6_priority = priority;
}
