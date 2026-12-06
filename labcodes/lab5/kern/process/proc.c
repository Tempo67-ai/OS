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
#include <sbi.h>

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

//lab4 Atomic process and address-space switch
void proc_run(struct proc_struct *proc)
{
    if (proc == current)
        return;
    bool flag;
    local_intr_save(flag);
    struct proc_struct *prev = current;
    current = proc;
    lsatp(proc->pgdir);
    switch_to(&prev->context, &proc->context);
    local_intr_restore(flag);
}

//lab5 function2 2411020 update alloc_proc
static struct proc_struct *alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc == NULL)
        return NULL;
    memset(proc, 0, sizeof(*proc));
    proc->state = PROC_UNINIT;
    proc->pid = -1;
    proc->pgdir = boot_pgdir_pa;
    list_init(&proc->list_link);
    list_init(&proc->hash_link);
    return proc;
}


// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return strncpy(proc->name, name, PROC_NAME_LEN);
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

//lab5 function2 2411020 update kernel_thread
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    if (fn == NULL)
        return -E_INVAL;
    struct trapframe tf = {0};
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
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

//lab5 function3 2411020 update copy_mm
static void release_mm(struct mm_struct *mm)
{
    if (mm != NULL && mm_count_dec(mm) == 0) {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
    }
}

static int copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *source = current->mm;
    if (source == NULL)
        return 0;
    struct mm_struct *mm = source;
    if (!(clone_flags & CLONE_VM)) {
        mm = mm_create();
        if (mm == NULL)
            return -E_NO_MEM;
        int ret = setup_pgdir(mm);
        if (ret != 0) {
            mm_destroy(mm);
            return ret;
        }
        lock_mm(source);
        ret = dup_mmap(mm, source);
        unlock_mm(source);
        if (ret != 0) {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
            return ret;
        }
    }
    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}



//lab5 function2 2411020


//lab5 function3 2411020
static void copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE - sizeof(*tf));
    *proc->tf = *tf;
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = stack ? stack : (uintptr_t)proc->tf;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}

int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (nr_process >= MAX_PROCESS)
        return -E_NO_FREE_PROC;
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
        return -E_NO_MEM;
    int ret = setup_kstack(proc);
    if (ret != 0)
        goto free_proc;
    ret = copy_mm(clone_flags, proc);
    if (ret != 0)
        goto free_stack;

    copy_thread(proc, stack, tf);
    proc->parent = current;
    bool flag;
    local_intr_save(flag);
    proc->pid = get_pid();
    hash_proc(proc);
    set_links(proc);
    wakeup_proc(proc);
    local_intr_restore(flag);
    return proc->pid;

free_stack:
    put_kstack(proc);
free_proc:
    kfree(proc);
    return ret;
}


//lab5 function4 2411020
int do_exit(int error_code)
{
    assert(current != idleproc && current != initproc);
    if (current->mm != NULL) {
        struct mm_struct *mm = current->mm;
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
        lsatp(boot_pgdir_pa);
        release_mm(mm);
    }

    bool flag;
    local_intr_save(flag);
    current->exit_code = error_code;
    current->state = PROC_ZOMBIE;
    if (current->parent->wait_state == WT_CHILD)
        wakeup_proc(current->parent);
    while (current->cptr != NULL) {
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (initproc->cptr != NULL)
            initproc->cptr->yptr = child;
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE && initproc->wait_state == WT_CHILD)
            wakeup_proc(initproc);
    }
    schedule();
    local_intr_restore(flag);
    panic("zombie resumed");
}

int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

int do_kill(int pid)
{
    bool flag;
    local_intr_save(flag);
    struct proc_struct *proc = find_proc(pid);
    int ret = -E_INVAL;
    if (proc != NULL && proc != initproc && proc->state != PROC_ZOMBIE &&
        !(proc->flags & PF_EXITING)) {
        proc->flags |= PF_EXITING;
        if (proc->wait_state & WT_INTERRUPTED)
            wakeup_proc(proc);
        ret = 0;
    }
    local_intr_restore(flag);
    return ret;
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


//lab5 function2 2411020




//lab5 function2 2411020
int do_wait(int pid, int *code_store)
{
    if (code_store != NULL &&
        !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(*code_store), 1))
        return -E_INVAL;

    bool flag;
    local_intr_save(flag);
    for (;;) {
        if (current->flags & PF_EXITING)
            do_exit(-E_KILLED);

        bool has_child = 0;
        for (struct proc_struct *child = current->cptr; child != NULL; child = child->optr) {
            if (pid != 0 && child->pid != pid)
                continue;
            has_child = 1;
            if (child->state != PROC_ZOMBIE)
                continue;
            if (code_store != NULL &&
                !copy_to_user(current->mm, code_store, &child->exit_code, sizeof(*code_store))) {
                local_intr_restore(flag);
                return -E_INVAL;
            }
            unhash_proc(child);
            remove_links(child);
            local_intr_restore(flag);
            put_kstack(child);
            kfree(child);
            return 0;
        }
        if (!has_child) {
            local_intr_restore(flag);
            return -E_BAD_PROC;
        }
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
    }
}

static int load_icode(unsigned char *binary, size_t size)
{
    struct elfhdr elf;
    if (size < sizeof(elf))
        return -E_INVAL_ELF;
    memcpy(&elf, binary, sizeof(elf));
    if (elf.e_magic != ELF_MAGIC || elf.e_elf[0] != 2 || elf.e_elf[1] != 1 ||
        elf.e_machine != 243 || elf.e_phentsize != sizeof(struct proghdr) ||
        elf.e_phoff > size || elf.e_phnum > (size - elf.e_phoff) / sizeof(struct proghdr))
        return -E_INVAL_ELF;

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
        return -E_NO_MEM;
    int ret = setup_pgdir(mm);
    if (ret != 0)
        goto free_mm;

    bool entry_found = 0;
    for (size_t i = 0; i < elf.e_phnum; i++) {
        struct proghdr ph;
        memcpy(&ph, binary + elf.e_phoff + i * sizeof(ph), sizeof(ph));
        if (ph.p_type != ELF_PT_LOAD)
            continue;
        ret = -E_INVAL_ELF;
        if (ph.p_filesz > ph.p_memsz || ph.p_offset > size ||
            ph.p_filesz > size - ph.p_offset)
            goto free_mappings;
        if (ph.p_memsz == 0)
            continue;
        if (ph.p_va < USERBASE || ph.p_va >= USTACKTOP - USTACKSIZE ||
            ph.p_memsz > USTACKTOP - USTACKSIZE - ph.p_va)
            goto free_mappings;

        uint32_t vm = 0, perm = PTE_U;
        if (ph.p_flags & ELF_PF_R) { vm |= VM_READ; perm |= PTE_R; }
        if (ph.p_flags & ELF_PF_W) { vm |= VM_WRITE; perm |= PTE_W; }
        if (ph.p_flags & ELF_PF_X) {
            vm |= VM_EXEC;
            perm |= PTE_X;
            if (ph.p_va <= elf.e_entry && elf.e_entry < ph.p_va + ph.p_memsz)
                entry_found = 1;
        }
        ret = mm_map(mm, ph.p_va, ph.p_memsz, vm, NULL);
        if (ret != 0)
            goto free_mappings;
        for (uintptr_t va = ROUNDDOWN(ph.p_va, PGSIZE); va < ph.p_va + ph.p_memsz; va += PGSIZE) {
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            if (page == NULL) {
                ret = -E_NO_MEM;
                goto free_mappings;
            }
            unsigned char *dst = page2kva(page);
            memset(dst, 0, PGSIZE);
            uintptr_t start = va < ph.p_va ? ph.p_va : va;
            uintptr_t limit = ph.p_va + ph.p_filesz;
            uintptr_t end = va + PGSIZE < limit ? va + PGSIZE : limit;
            if (start < end)
                memcpy(dst + (start - va), binary + ph.p_offset + (start - ph.p_va), end - start);
        }
    }
    if (!entry_found) {
        ret = -E_INVAL_ELF;
        goto free_mappings;
    }
    ret = mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE, VM_READ | VM_WRITE | VM_STACK, NULL);
    if (ret != 0)
        goto free_mappings;
    for (uintptr_t va = USTACKTOP - 4 * PGSIZE; va < USTACKTOP; va += PGSIZE) {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, PTE_U | PTE_R | PTE_W);
        if (page == NULL) {
            ret = -E_NO_MEM;
            goto free_mappings;
        }
        memset(page2kva(page), 0, PGSIZE);
    }

    struct mm_struct *old_mm = current->mm;
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);
    release_mm(old_mm);
    asm volatile("fence.i" ::: "memory");

    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(*tf));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf.e_entry;
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE | SSTATUS_SUM) &
                 ~(SSTATUS_SPP | SSTATUS_SIE);
    return 0;

free_mappings:
    exit_mmap(mm);
    put_pgdir(mm);
free_mm:
    mm_destroy(mm);
    return ret;
}

int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    char new_name[PROC_NAME_LEN + 1] = {0};
    if (len > PROC_NAME_LEN)
        len = PROC_NAME_LEN;
    if ((len && !copy_from_user(current->mm, new_name, name, len, 0)) ||
        !user_mem_check(current->mm, (uintptr_t)binary, size, 0))
        return -E_INVAL;

    int ret = load_icode(binary, size);
    if (ret == 0)
        set_proc_name(current, new_name);
    return ret;
}

static int kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    bool flag;
    local_intr_save(flag);
    struct trapframe *tf = (struct trapframe *)(current->kstack + KSTACKSIZE - sizeof(*tf));
    current->tf = tf;
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret == 0) {
        current->tf = NULL;
        forkrets(tf);
        panic("forkrets returned");
    }
    local_intr_restore(flag);
    return ret;
}

static int user_main(void *arg)
{
#ifdef TEST
    return KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    return KERNEL_EXECVE(exit);
#endif
}

static int init_main(void *arg)
{
    size_t free_pages = nr_free_pages();
    int pid = kernel_thread(user_main, NULL, 0);
    assert(pid > 0);
    while (do_wait(0, NULL) == 0)
        ;
    cprintf("all user-mode processes have quit.\n");
    assert(nr_process == 2 && current == initproc && current->cptr == NULL);
    assert(free_pages == nr_free_pages());
    cprintf("init check memory pass.\n");
    sbi_shutdown();
    panic("shutdown returned");
}

void proc_init(void)
{
    list_init(&proc_list);
    for (size_t i = 0; i < HASH_LIST_SIZE; i++)
        list_init(hash_list + i);
    idleproc = alloc_proc();
    assert(idleproc != NULL);
    extern char bootstack[];
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;

    int pid = kernel_thread(init_main, NULL, 0);
    assert(pid == 1);
    initproc = find_proc(pid);
    set_proc_name(initproc, "init");
}

void cpu_idle(void)
{
    for (;;) {
        if (current->need_resched)
            schedule();
        asm volatile("wfi");
    }
}
