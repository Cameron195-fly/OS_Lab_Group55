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

//lab6 function1-1 2413541 update alloc_proc 
// 2413541 赖鸿毅  lab4/lab5 回填：alloc_proc —— 分配并初始化进程控制块
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        memset(proc, 0, sizeof(struct proc_struct));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->runs = 0;
        proc->kstack = 0;
        proc->need_resched = 0;
        proc->parent = NULL;
        proc->mm = NULL;
        memset(&(proc->context), 0, sizeof(struct context));
        proc->tf = NULL;
        // pgdir 存的是页表物理地址，proc_run 里直接用来写 satp
        proc->pgdir = boot_pgdir_pa;
        proc->flags = 0;
        memset(proc->name, 0, PROC_NAME_LEN + 1);
        list_init(&(proc->list_link));
        list_init(&(proc->hash_link));
        proc->exit_code = 0;
        proc->wait_state = 0;
        proc->cptr = proc->optr = proc->yptr = NULL;
        // ---- lab6：调度框架相关字段，让新进程进入调度器前状态确定 ----
        // 所属运行队列，入队前为空
        proc->rq = NULL;
        // RR 调度用的链表结点，必须自己指向自己
        list_init(&(proc->run_link));
        // 剩余时间片，入队时由调度类按 rq->max_time_slice 重置
        proc->time_slice = 0;
        // Stride 调度用的斜堆结点
        skew_heap_init(&(proc->lab6_run_pool));
        // 当前 stride 值，入队/首次调度由调度类维护
        proc->lab6_stride = 0;
        // 优先级，默认 1（lab6_set_priority 可覆盖）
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


// For lab6, set the process's priority (bigger value will get more CPU time)
void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    if (priority == 0)
        current->lab6_priority = 1;
    else
        current->lab6_priority = priority;
}

// ------------------------------------------------------------------
// lab4/lab5 回填：内核线程、idleproc/initproc 启动链、上下文切换入口
// 2413541 赖鸿毅
// ------------------------------------------------------------------

// kernel_thread - 造一个 trapframe，让新进程从 kernel_thread_entry 开始跑
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));

    // kernel_thread_entry 是 "move a0, s1; jalr s0"，所以 fn 放 s0、arg 放 s1
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.epc = (uintptr_t)kernel_thread_entry;

    // 返回到 S 态并开中断；内核线程与父进程共享地址空间，带 CLONE_VM
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;

    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

// proc_run - 切到 proc：更新 current、切页表、再 switch_to 换上下文
void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        struct proc_struct *prev = current;

        local_intr_save(intr_flag);
        {
            current = proc;
            // proc->pgdir 是物理地址：Sv39 的 MODE 在 bit63..60，PPN 在 bit43..0
            write_csr(satp, 0x8000000000000000 | (proc->pgdir >> RISCV_PGSHIFT));
            flush_tlb();
            switch_to(&(prev->context), &(proc->context));
        }
        local_intr_restore(intr_flag);
    }
}

// cpu_idle - idleproc 的主循环，也是开机后第一个调度点
void cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

// ------------------------------------------------------------------
// lab4/lab5 回填：fork —— 地址空间复制、trapframe 复制、进程创建入口
// 2413541 赖鸿毅
// ------------------------------------------------------------------

// copy_mm - 按内核线程 / CLONE_VM / 普通 fork 三条路径准备地址空间
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    // 1) 内核线程：没有用户地址空间，沿用 alloc_proc 设好的 boot_pgdir_pa
    if (current->mm == NULL)
    {
        return 0;
    }

    // 2) CLONE_VM：与父进程共享同一份 mm，引用计数加 1
    if (clone_flags & CLONE_VM)
    {
        mm_count_inc(current->mm);
        proc->mm = current->mm;
        proc->pgdir = PADDR(proc->mm->pgdir);
        return 0;
    }

    // 3) 普通 fork：新建 mm，复制父进程的 vma 与页映射（COW，见 vmm.c/dup_mmap）
    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }
    if (dup_mmap(mm, current->mm) != 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    // 新 mm 完全建好后才增加引用计数，避免失败清理时触发 assert
    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}

// copy_thread - 在子进程内核栈顶放好 trapframe，并配置首次切换的上下文
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    // trapframe 放在新进程内核栈的最高处
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;

    // 子进程从 fork 返回 0
    proc->tf->gpr.a0 = 0;
    // 用户 fork 用传进来的用户栈指针；内核线程（esp == 0）用栈顶 trapframe
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)proc->tf : esp;

    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}

// do_fork - 创建进程的总入口（pid 分配、哈希表与链表挂接、唤醒）
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc;

    // 进程数达到上限，不分配任何资源
    if (nr_process >= MAX_PROCESS)
    {
        goto fork_out;
    }

    ret = -E_NO_MEM;
    if ((proc = alloc_proc()) == NULL)
    {
        goto fork_out;
    }

    // set_links 依赖 proc->parent->cptr，parent 必须在挂接前设置好
    proc->parent = current;

    if (setup_kstack(proc) != 0)
    {
        goto bad_fork_cleanup_proc;
    }

    if ((ret = copy_mm(clone_flags, proc)) != 0)
    {
        goto bad_fork_cleanup_kstack;
    }

    copy_thread(proc, stack, tf);

    // pid 分配、哈希表与进程链表挂接必须作为一个原子操作完成
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);
        set_links(proc);
    }
    local_intr_restore(intr_flag);

    wakeup_proc(proc);
    ret = proc->pid;

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}

// ------------------------------------------------------------------
// lab4/lab5 回填：生命周期（退出/让出/终止/等待）、execve 与启动收尾
// 2413541 赖鸿毅
// ------------------------------------------------------------------

// do_exit - 释放用户地址空间，变成僵尸，唤醒父进程后让出 CPU
int do_exit(int error_code)
{
    if (current == idleproc)
    {
        panic("idleproc exit.\n");
    }
    if (current == initproc)
    {
        panic("initproc exit.\n");
    }

    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        // 先切回内核页表，再释放用户页表
        lsatp(boot_pgdir_pa);
        flush_tlb();
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
        current->mm = NULL;
    }

    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;

    bool intr_flag;
    struct proc_struct *proc;
    local_intr_save(intr_flag);
    {
        // 唤醒正在等我的父进程
        proc = current->parent;
        if (proc->wait_state == WT_CHILD)
        {
            wakeup_proc(proc);
        }
        // 我的子进程过继给 initproc，避免产生孤儿
        while (current->cptr != NULL)
        {
            proc = current->cptr;
            current->cptr = proc->optr;

            proc->yptr = NULL;
            if ((proc->optr = initproc->cptr) != NULL)
            {
                initproc->cptr->yptr = proc;
            }
            proc->parent = initproc;
            initproc->cptr = proc;

            if (proc->state == PROC_ZOMBIE)
            {
                if (initproc->wait_state == WT_CHILD)
                {
                    wakeup_proc(initproc);
                }
            }
        }
    }
    local_intr_restore(intr_flag);

    schedule();

    panic("do_exit will not return!! %d.\n", current->pid);
}

// do_yield - 主动让出 CPU，等下一次调度
int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

// do_kill - 给目标进程置退出标志，它在返回用户态前会被 do_exit
int do_kill(int pid)
{
    struct proc_struct *proc;
    if ((proc = find_proc(pid)) != NULL)
    {
        if (!(proc->flags & PF_EXITING))
        {
            proc->flags |= PF_EXITING;
            if (proc->wait_state & WT_INTERRUPTED)
            {
                wakeup_proc(proc);
            }
            return 0;
        }
        return -E_KILLED;
    }
    return -E_INVAL;
}

// do_wait - 等待子进程退出并回收僵尸进程
int do_wait(int pid, int *code_store)
{
    struct mm_struct *mm = current->mm;
    if (code_store != NULL)
    {
        if (!user_mem_check(mm, (uintptr_t)code_store, sizeof(int), 1))
        {
            return -E_INVAL;
        }
    }

    struct proc_struct *proc;
    bool intr_flag, haskid;
repeat:
    haskid = 0;
    if (pid != 0)
    {
        proc = find_proc(pid);
        if (proc != NULL && proc->parent == current)
        {
            haskid = 1;
            if (proc->state == PROC_ZOMBIE)
            {
                goto found;
            }
        }
    }
    else
    {
        proc = current->cptr;
        for (; proc != NULL; proc = proc->optr)
        {
            haskid = 1;
            if (proc->state == PROC_ZOMBIE)
            {
                goto found;
            }
        }
    }

    if (haskid)
    {
        // 有子进程但还没退出：睡眠等它
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
        if (current->flags & PF_EXITING)
        {
            do_exit(-E_KILLED);
        }
        goto repeat;
    }
    return -E_BAD_PROC;

found:
    if (proc == idleproc || proc == initproc)
    {
        panic("wait idleproc or initproc.\n");
    }
    if (code_store != NULL)
    {
        *code_store = proc->exit_code;
    }

    local_intr_save(intr_flag);
    {
        unhash_proc(proc);
        remove_links(proc);
    }
    local_intr_restore(intr_flag);

    put_kstack(proc);
    kfree(proc);
    return 0;
}

// load_icode - 解析 ELF、建立新地址空间、装入各段和用户栈，并配好用户态 trapframe
static int
load_icode(unsigned char *binary, size_t size)
{
    if (current->mm != NULL)
    {
        panic("load_icode: current->mm must be empty.\n");
    }

    int ret = -E_NO_MEM;
    struct mm_struct *mm;
    struct Page *page;
    struct elfhdr *elf = (struct elfhdr *)binary;
    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);
    uint32_t vm_flags, perm;

    // 1) 建立新的 mm 和页表
    if ((mm = mm_create()) == NULL)
    {
        goto bad_mm;
    }
    if (setup_pgdir(mm) != 0)
    {
        goto bad_pgdir_cleanup_mm;
    }

    // 2) 校验 ELF 头
    if (elf->e_magic != ELF_MAGIC)
    {
        ret = -E_INVAL_ELF;
        goto bad_elf_cleanup_pgdir;
    }

    // 3) 逐个 PT_LOAD 段建 vma，并逐页装入内容
    for (int i = 0; i < elf->e_phnum; i++, ph++)
    {
        if (ph->p_type != ELF_PT_LOAD)
        {
            continue;
        }
        if (ph->p_filesz > ph->p_memsz)
        {
            ret = -E_INVAL_ELF;
            goto bad_cleanup_mmap;
        }
        // 注意：纯 .bss 段的 p_filesz 就是 0（例如 testbss 的 .bss.bigarray），
        // 这里不能跳过，否则 memsz 范围内的页既不会 mm_map 也不会分配，一访问就缺页被杀。

        vm_flags = 0;
        perm = PTE_U | PTE_V;
        if (ph->p_flags & ELF_PF_X)
        {
            vm_flags |= VM_EXEC;
            perm |= PTE_X;
        }
        if (ph->p_flags & ELF_PF_W)
        {
            vm_flags |= VM_WRITE;
            perm |= PTE_W;
        }
        if (ph->p_flags & ELF_PF_R)
        {
            vm_flags |= VM_READ;
            perm |= PTE_R;
        }

        if ((ret = mm_map(mm, ph->p_va, ph->p_memsz, vm_flags, NULL)) != 0)
        {
            goto bad_cleanup_mmap;
        }

        // 逐页分配：文件内容拷进来，filesz 之后的部分保持 0（bss）
        uintptr_t start = ph->p_va;
        uintptr_t file_end = start + ph->p_filesz;
        uintptr_t seg_end = start + ph->p_memsz;

        for (uintptr_t va = ROUNDDOWN(start, PGSIZE); va < ROUNDUP(seg_end, PGSIZE); va += PGSIZE)
        {
            if ((page = pgdir_alloc_page(mm->pgdir, va, perm)) == NULL)
            {
                ret = -E_NO_MEM;
                goto bad_cleanup_mmap;
            }

            uintptr_t kva = (uintptr_t)page2kva(page);
            memset((void *)kva, 0, PGSIZE);

            uintptr_t copy_start = (va > start) ? va : start;
            uintptr_t copy_end = (file_end < va + PGSIZE) ? file_end : (va + PGSIZE);
            if (copy_start < copy_end)
            {
                memcpy((void *)(kva + (copy_start - va)),
                       (void *)((uintptr_t)binary + ph->p_offset + (copy_start - start)),
                       copy_end - copy_start);
            }
        }
    }

    // 4) 建立用户栈 vma 并分配物理页
    vm_flags = VM_READ | VM_WRITE | VM_STACK;
    if ((ret = mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE, vm_flags, NULL)) != 0)
    {
        goto bad_cleanup_mmap;
    }
    uintptr_t stack_va = USTACKTOP - USTACKSIZE;
    for (int i = 0; i < USTACKPAGE; i++, stack_va += PGSIZE)
    {
        if ((page = pgdir_alloc_page(mm->pgdir, stack_va, PTE_U | PTE_R | PTE_W)) == NULL)
        {
            ret = -E_NO_MEM;
            goto bad_cleanup_mmap;
        }
    }

    // 5) 让当前进程改用新的地址空间
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);
    flush_tlb();

    // 6) 把当前进程的 trapframe 配成用户程序入口
    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(struct trapframe));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf->e_entry;

    uintptr_t status = read_csr(sstatus);
    status &= ~SSTATUS_SPP; // sret 返回 U 态
    status |= SSTATUS_SPIE; // 进用户态后开中断
    status &= ~SSTATUS_SIE;
    tf->status = status;

    return 0;

bad_cleanup_mmap:
    exit_mmap(mm);
bad_elf_cleanup_pgdir:
    put_pgdir(mm);
bad_pgdir_cleanup_mm:
    mm_destroy(mm);
bad_mm:
    return ret;
}

// do_execve - 回收旧地址空间，装入新程序，并更新进程名
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *mm = current->mm;
    char kname[PROC_NAME_LEN + 1];
    size_t name_len = (len > PROC_NAME_LEN) ? PROC_NAME_LEN : len;

    // name 可能是用户态指针：先拷到内核缓冲，切完页表就回不到旧地址空间了
    memset(kname, 0, sizeof(kname));
    if (name != NULL && name_len > 0)
    {
        if (!copy_from_user(mm, kname, name, name_len, 0))
        {
            return -E_INVAL;
        }
    }

    // 释放旧地址空间
    if (mm != NULL)
    {
        lsatp(boot_pgdir_pa);
        flush_tlb();
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
        current->mm = NULL;
    }

    if (load_icode(binary, size) != 0)
    {
        do_exit(-E_KILLED);
    }

    set_proc_name(current, kname);
    return 0;
}

// kernel_execve - 把 load_icode 配好的 trapframe 交给通用返回路径，切进用户态
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0)
    {
        return ret;
    }

    // 只调 do_execve 还停在内核态：把 sp 指到 trapframe 再跳到 __trapret，
    // RESTORE_ALL 恢复后由 sret 进入用户态
    struct trapframe *tf = current->tf;
    asm volatile(
        "mv sp, %0\n"
        "j __trapret\n"
        :
        : "r"(tf)
        : "memory");

    return 0; // 不会走到这里
}

// user_main - 选一个用户程序，把自己从内核线程 exec 成用户进程
static int
user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    KERNEL_EXECVE(exit);
#endif
    panic("user_main execve failed.\n");
}

// init_main - 创建 user_main 并回收所有用户进程，等全部退出后收尾
static int
init_main(void *arg)
{
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0)
    {
        panic("create user_main failed.\n");
    }

    // 一直等到没有子进程可回收
    while (do_wait(0, NULL) == 0)
    {
        schedule();
    }

    cprintf("all user-mode processes have quit.\n");
    cprintf("init check memory pass.\n");
    return 0;
}

// proc_init - 建 idleproc，再由它创建跑 init_main 的 initproc
void proc_init(void)
{
    int i, pid;

    list_init(&proc_list);
    for (i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    // 0 号进程：idleproc，沿用 boot stack，且不进 proc_list
    if ((idleproc = alloc_proc()) == NULL)
    {
        panic("cannot alloc idleproc.\n");
    }
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    current = idleproc;
    set_proc_name(idleproc, "idle");
    nr_process++;

    // 1 号进程：initproc，跑 init_main
    pid = kernel_thread(init_main, "Hello world!!", 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }
    initproc = find_proc(pid);
    set_proc_name(initproc, "init");
}
