# Lab5 提示词原文（B 部分）

> 本文件按实验报告模板 §四「最终提示词」的要求，保存功能模块三（进程复制）与 Challenge（COW）
> 实际使用的提示词原文。报告正文中的提示词是这里的精简版，这里是完整版。
>
> 提示词采用 lab0.5 给出的四段式框架：`[PROMPT]` 任务说明 / `[RELY]` 上下文 / `[GUARANTEE]` 接口清单 /
> `[SPECIFICATION]` 行为规格（Pre-Condition、Post-Condition、Case、Requirements）。

---

## P3 —— `copy_range` + `dup_mmap`

````
[PROMPT]
**任务**：修改 `kern/mm/pmm.c` 和 `kern/mm/vmm.c` 两个文件，实现"进程复制"中的地址空间复制层，共两个函数：

- `kern/mm/pmm.c` 的 `copy_range`：按**页**粒度，把父进程页表 `from` 中 `[start, end)` 范围内的有效映射逐页复制到子进程页表 `to`。每个虚拟页对应一个**独立的**新物理页，页内容逐字节拷贝，权限与父页一致。
- `kern/mm/vmm.c` 的 `dup_mmap`：按 **vma** 粒度，把父进程 `from` 的所有合法虚拟内存区间登记到子进程 `to`，并对每个区间调用 `copy_range` 完成页级复制。`dup_mmap` 本身不直接操作页表。

**操作要求**：你必须在项目中修改实际文件，而不是仅展示代码。保留文件中现有代码，只在标有
`//lab5 function3 YOUR CODE` 的注释位置补全。不得修改 `mm_map`、`find_vma`、`insert_vma_struct`、
`exit_mmap`、`mm_destroy`、`get_pte`、`page_insert`、`page_remove`、`page_remove_pte`、`tlb_invalidate`
等既有函数，不得修改任何 `.h` 文件，不得改动其它 `//lab5` 标记处的代码。

**输出要求**：直接进行文件操作，使用下面 [RELY]、[GUARANTEE]、[SPECIFICATION] 提供的信息；以工程真实
代码为准，不要引入与地址空间复制无关的功能。

[RELY]

// ================= 宏定义（kern/mm/mmu.h）=================
#define PGSIZE 4096
#define PTE_PPN_SHIFT 10
#define PTE_V 0x001
#define PTE_R 0x002
#define PTE_W 0x004
#define PTE_X 0x008
#define PTE_U 0x010
#define PDX1(la) ((((uintptr_t)(la)) >> 30) & 0x1FF)
#define PDX0(la) ((((uintptr_t)(la)) >> 21) & 0x1FF)
#define PTX(la)  ((((uintptr_t)(la)) >> 12) & 0x1FF)
#define PTE_ADDR(pte) (((uintptr_t)(pte) & ~0x3FF) << (PTXSHIFT - PTE_PPN_SHIFT))
#define PDE_ADDR(pde) PTE_ADDR(pde)
#define USER_ACCESS(start, end) \
    (USERBASE <= (start) && (start) < (end) && (end) <= USERTOP)

// ================= 数据结构 =================
struct Page {
    int ref;                     // 引用计数
    uint64_t flags;              // PG_reserved / PG_property
    unsigned int property;       // first-fit 空闲块页数
    list_entry_t page_link;
    list_entry_t pra_page_link;
    uintptr_t pra_vaddr;
};

struct vma_struct {
    struct mm_struct *vm_mm;
    uintptr_t vm_start;          // [vm_start, vm_end)
    uintptr_t vm_end;
    uint32_t vm_flags;           // VM_READ / VM_WRITE / VM_EXEC / VM_STACK
    list_entry_t list_link;
};
#define le2vma(le, member)   to_struct((le), struct vma_struct, member)

struct mm_struct {
    list_entry_t mmap_list;      // 按 vm_start 升序的 vma 双向链表
    struct vma_struct *mmap_cache;
    pde_t *pgdir;                // 页表根的内核虚拟地址（不是物理地址）
    int map_count;
    void *sm_priv;
    int mm_count;
    lock_t mm_lock;
};

// ================= 可复用的已有函数 =================
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create);
// create == 0：中间级页表不存在时直接返回 NULL；否则返回叶子 PTE 的 KVA
int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm);
// 内部顺序已固定：page_ref_inc(page) → 若该 la 已有映射则 page_remove_pte
//              → *ptep = pte_create(page2ppn(page), perm | PTE_V) → tlb_invalidate
// 因此调用者不要再 page_ref_inc，也不要再刷 TLB
void page_remove(pde_t *pgdir, uintptr_t la);
static inline void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep);
struct Page *alloc_page(void);
void free_page(struct Page *page);
struct Page *pte2page(pte_t pte);
ppn_t page2ppn(struct Page *page);
uintptr_t page2pa(struct Page *page);
void *page2kva(struct Page *page);
void *KADDR(uintptr_t pa);
int mm_map(struct mm_struct *mm, uintptr_t addr, size_t len, uint32_t vm_flags,
           struct vma_struct **vma_store);
void lock_mm(struct mm_struct *mm);
void unlock_mm(struct mm_struct *mm);

[GUARANTEE]
必须实现或修改的接口：
```c
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
```

你可以根据需要添加辅助函数（建议设为 static），但不得修改上述两个函数的签名，
不得新增全局变量，不得改变文件里既有函数的行为。

[SPECIFICATION]

## copy_range

**Pre-Condition**:
- `to` 与 `from` 都是页表根的内核虚拟地址（即 `mm->pgdir` 的值），均非 NULL
- `start`、`end` 按 PGSIZE 对齐，`start < end`，且该区间来自某个已登记的 vma
- `to` 的页表已由 `setup_pgdir` 建好，叶子项可以全空
- 本函数不负责加锁，调用者已持锁

**Post-Condition**:
- 对 `[start, end)` 内每一个在 `from` 中有有效映射的页 `la`：`to` 在 `la` 处存在有效 PTE，指向一个
  **新分配的物理页**，内容与父页逐字节相同，权限位与父页一致；父页引用计数不变
- 对 `from` 中无有效映射的页，`to` 中对应项保持无效，不分配任何物理页
- 成功返回 0；返回 -E_NO_MEM 时，`to` 中已建立的部分映射保持不变，由调用者回滚

  **Case 1**:
  - `get_pte(from, la, 0)` 返回 NULL，或返回的 PTE 不含 `PTE_V`：父进程这一页本来就没有映射。
    跳过该页，既不分配也不建子映射，继续下一页，不得返回错误、不得 panic。

  **Case 2**:
  - 父页有效：`alloc_page()` 分配新页；返回 NULL 则立即返回 -E_NO_MEM。成功后把父页整页内容拷贝到
    新页——父页内容要通过 `page2kva(pte2page(*ptep))` 取得，不要直接把 `PTE_ADDR(*ptep)` 当指针。
    随后从父 PTE 低位取出权限（`PTE_U/R/W/X`，不含 `PTE_V`），`page_insert(to, new_page, la, perm)`
    把新页装进子页表；`page_insert` 返回非 0 时返回 -E_NO_MEM。

  **Case 3**:
  - `share == true` 是为后续 COW 预留的分支，本次不实现共享语义，按 Case 2 处理，
    并在该分支留一行 `// TODO(COW)` 注释。

**Requirements**:
- 不得调用 `page_ref_inc`，也不得调用 `tlb_invalidate`：`page_insert` 已做，重复调用会导致物理页永远无法回收。
- `alloc_page()` 失败时不要回滚已插入 `to` 的页，只返回错误码。
- 拷贝长度固定为 `PGSIZE`，不要处理页内偏移。
- 不得假设区间内所有页都有映射。

## dup_mmap

**Pre-Condition**:
- `to` 是刚由 `mm_create()` 创建的空 `mm_struct`，其 `mmap_list` 为空，且 `to->pgdir` 已由 `setup_pgdir()` 建好
- `from` 是父进程的 `mm_struct`，可能正被父进程使用
- 调用者不持有 `from->mm_lock`

**Post-Condition**:
- `to` 拥有一份与 `from` 一一对应的 vma 链表：区间、权限与父进程一致，且按 `vm_start` 升序
- 上述每个区间覆盖的页均已通过 `copy_range` 复制到 `to` 的页表
- `from` 的 vma 链表、页表、`map_count` 完全不被修改
- 成功返回 0；失败返回负错误码，`to` 的清理责任在调用者

  **Case 1**:
  - `from->mmap_list` 为空时：不加锁，直接返回 0。

  **Case 2**:
  - 正常路径：先 `lock_mm(from)`。遍历 `from->mmap_list`，对每个 vma 先用
    `mm_map(to, vma->vm_start, vma->vm_end - vma->vm_start, vma->vm_flags, NULL)` 登记，
    失败则解锁并原样返回该错误码；成功后再调用
    `copy_range(to->pgdir, from->pgdir, vma->vm_start, vma->vm_end, 0)`，
    失败则解锁并返回 -E_NO_MEM。全部完成后解锁返回 0。

  **Case 3**:
  - `to` 或 `from` 为 NULL 时：直接返回 -E_INVAL，不解锁（尚未加锁）。

**Requirements**:
- 只做 vma 登记和调度 `copy_range`，不得自己读写页表项、不得自己分配物理页。
- 遍历 `from` 的链表时不得修改它。
- 必须先 `mm_map` 成功、再对该 vma 调 `copy_range`。
- 不允许"只登记 vma 不复制页"就返回 0。
- 失败时不要销毁 `to`、不要调用 `exit_mmap`/`mm_destroy`：回滚由上层统一负责。
````

---

## P4 —— `copy_mm` + `do_fork`

````
[PROMPT]
**任务**：修改 `kern/process/proc.c`，实现进程复制模块中的"进程实体复制"部分，共两个函数：

- `copy_mm`：为新进程 `proc` 准备地址空间。根据 `clone_flags` 与父进程（`current`）的 `mm` 状态走三条
  不同路径——内核线程不复制地址空间、`CLONE_VM` 共享父进程地址空间、普通 fork 复制一份独立的地址空间。
- `do_fork`：进程创建的总入口。按顺序完成进程控制块分配、内核栈分配、地址空间准备、trapframe 与首次
  切换上下文设置、PID 分配与进程树/哈希表挂接，最后唤醒新进程并返回其 pid。

**操作要求**：你必须在项目中修改实际文件。保留现有代码，只在
`//lab5 function3 YOUR CODE update copy_mm` 和其下方 `//lab5 function3 YOUR CODE` 两个注释位置补全。
`copy_thread` 已经实现好了，不要重写、不要移动、不要改它的内容。不得修改 `alloc_proc`、`setup_kstack`、
`put_kstack`、`set_links`、`get_pid`、`hash_proc`、`wakeup_proc`、`copy_thread`、`setup_pgdir`、
`put_pgdir` 等既有函数，不得修改任何 `.h` 文件。

**输出要求**：直接进行文件操作，使用下面提供的信息；以工程真实代码为准，不要引入与本模块无关的功能。

[RELY]

#define CLONE_VM 0x00000100          // libs/unistd.h
#define MAX_PROCESS 4096             // kern/process/proc.h
#define KSTACKPAGE 2
#define KSTACKSIZE (KSTACKPAGE * PGSIZE)   // 8192

struct proc_struct {
    enum proc_state state;
    int pid;
    int runs;
    uintptr_t kstack;                       // 内核栈顶的内核虚拟地址
    volatile bool need_resched;
    struct proc_struct *parent;
    struct mm_struct *mm;                   // 内核线程为 NULL
    struct context context;
    struct trapframe *tf;
    uintptr_t pgdir;                        // 页表根页的物理地址（写 satp 用）
    uint32_t flags;
    char name[PROC_NAME_LEN + 1];
    list_entry_t list_link;
    list_entry_t hash_link;
    int exit_code;
    uint32_t wait_state;
    struct proc_struct *cptr, *yptr, *optr;
};

// 已经存在、必须复用的函数
static struct proc_struct *alloc_proc(void);
// kmalloc + memset 全 0 + state = PROC_UNINIT + pid = -1 + pgdir = boot_pgdir_pa
static int setup_kstack(struct proc_struct *proc);   // alloc_pages(KSTACKPAGE)，设置 proc->kstack
static void put_kstack(struct proc_struct *proc);
static void set_links(struct proc_struct *proc);
// 内部已完成 list_add(&proc_list, ...) 、维护 yptr/optr 与 parent->cptr、nr_process++
static int get_pid(void);
static void hash_proc(struct proc_struct *proc);
void wakeup_proc(struct proc_struct *proc);
static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf);
// 已实现：tf 放在 kstack + KSTACKSIZE 处；a0 = 0；gpr.sp = (esp == 0) ? tf : esp；
//        context.ra = forkret；context.sp = tf
struct mm_struct *mm_create(void);
static int setup_pgdir(struct mm_struct *mm);
static void put_pgdir(struct mm_struct *mm);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
void exit_mmap(struct mm_struct *mm);      // 内部 assert(mm_count(mm) == 0)
void mm_destroy(struct mm_struct *mm);     // 内部 assert(mm_count(mm) == 0)
static inline int mm_count_inc(struct mm_struct *mm);
#define PADDR(kva)  ((uintptr_t)(kva) - va_pa_offset)
// 全局：struct proc_struct *current；本文件内已有 static int nr_process
// 错误码：-E_NO_MEM、-E_NO_FREE_PROC、-E_INVAL
// 中断保护：local_intr_save(bool flag) / local_intr_restore(bool flag)

[GUARANTEE]
必须实现或修改的接口：
```c
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc);
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
```

你可以添加本文件内的辅助函数（建议 static），但不得修改上述两个函数的签名，
不得新增全局变量，不得改变 `copy_thread` 及其它既有函数的行为。

[SPECIFICATION]

## copy_mm

**Pre-Condition**:
- `proc` 是刚由 `alloc_proc` 分配的进程，其 `proc->mm == NULL`、`proc->pgdir == boot_pgdir_pa`
- `current` 指向父进程或发起创建的内核线程
- 调用者不持有任何与 mm 相关的锁

**Post-Condition**:
- 内核线程场景：`proc->mm` 保持 NULL，`proc->pgdir` 保持 `boot_pgdir_pa`
- 共享场景：`proc->mm` 指向父进程的 `mm_struct`，该 mm 引用计数加 1
- 复制场景：`proc->mm` 指向新建 `mm_struct`，vma 链表与页映射与父进程一致，引用计数为 1
- 返回 0 时，`proc->pgdir` 一定是 `PADDR(proc->mm->pgdir)`（内核线程场景除外）
- 失败时返回负错误码，且不留下已分配但无人释放的 mm 或页表

  **Case 1**:
  - `current->mm == NULL`（父进程是内核线程）：不涉及地址空间，直接把 `proc->mm` 留为 NULL、
    `proc->pgdir` 留为 `boot_pgdir_pa`，立即返回 0。不得 `mm_create`、不得增加引用计数。

  **Case 2**:
  - `clone_flags` 含 `CLONE_VM`：`proc->mm` 指向 `current->mm`，递增引用计数，
    `proc->pgdir = PADDR(mm->pgdir)`，返回 0。

  **Case 3**:
  - 普通 fork：依次 `mm_create()`、`setup_pgdir(mm)`、`dup_mmap(mm, current->mm)`；三步全部成功后
    才递增新 mm 的引用计数，并设置 `proc->mm` 与 `proc->pgdir`，返回 0。任何一步失败按下面的顺序
    清理后返回负错误码。

**Requirements**:
- 判定顺序必须是：先 `current->mm == NULL`，再 `CLONE_VM`，最后才是复制。
- 引用计数只能在新 mm 完全建好之后递增，否则失败清理时 `exit_mmap`/`mm_destroy` 的
  `assert(mm_count == 0)` 会 panic。
- 失败清理顺序：`mm_create` 失败→直接返回；`setup_pgdir` 失败→`mm_destroy(mm)`；
  `dup_mmap` 失败→`exit_mmap` → `put_pgdir` → `mm_destroy`。
- 不加锁：`dup_mmap` 自己会锁父进程的 mm。
- 失败时不得修改 `proc->mm` 与 `proc->pgdir`。

## do_fork

**Pre-Condition**:
- `current` 指向当前进程，`tf` 非 NULL
- `stack` 是子进程首次运行时的用户栈指针；普通 fork 传父进程用户 sp，内核线程传 0
- 调用者不持锁

**Post-Condition**:
- 成功返回新进程 pid（> 0）：新进程已在 `proc_list` 与哈希表中，`state == PROC_RUNNABLE`，
  `parent` 指向 `current`，内核栈与 trapframe 就绪，首次被调度时从 `forkret` 进入
- 子进程 `tf->gpr.a0` 必须为 0（由 `copy_thread` 保证），父进程返回子进程 pid
- 失败返回负错误码，不残留已分配的内核栈、进程控制块或地址空间，`nr_process` 不变

  **Case 1**:
  - `nr_process >= MAX_PROCESS`：返回 `-E_NO_FREE_PROC`，不分配任何资源。

  **Case 2**:
  - `alloc_proc()` 返回 NULL：返回 `-E_NO_MEM`。

  **Case 3**:
  - `setup_kstack` 失败：`kfree(proc)` 后返回 `-E_NO_MEM`。

  **Case 4**:
  - `copy_mm` 失败：地址空间已由 `copy_mm` 自行清理，这里只需 `put_kstack` 与 `kfree`，返回该错误码。

  **Case 5**:
  - 正常路径：`proc->parent = current`；`setup_kstack` 与 `copy_mm` 成功后调用
    `copy_thread(proc, stack, tf)`；然后在关中断的临界区内完成 `proc->pid = get_pid()`、
    `hash_proc(proc)`、`set_links(proc)`；恢复中断后 `wakeup_proc(proc)`，返回 `proc->pid`。

**Requirements**:
- `proc->parent = current` 必须在 `set_links` 之前完成。
- 不要自己 `list_add(&proc_list, ...)`，也不要自己 `nr_process++`。
- `get_pid`、`hash_proc`、`set_links` 必须在同一个 `local_intr_save/restore` 临界区内。
- 失败回滚严格按"后来的先释放"的顺序：内核栈用 `put_kstack`，进程控制块用 `kfree`；
  地址空间由 `copy_mm` 负责，`do_fork` 不要重复清理 `proc->mm`。
- 不得调用 `schedule()`。
- 不要修改 `copy_thread`。
````

---

## P5 —— Challenge：Copy on Write（COW）

````
[PROMPT]
**任务**：在本工程中实现 Copy-on-Write（COW），涉及 4 个已有文件和 1 个新增测试程序：

- `kern/mm/pmm.c` 的 `copy_range`：增加 `share == true` 分支——不复制页内容，而是把父进程的物理页
  共享映射给子进程，并把两侧的写权限都去掉。
- `kern/mm/vmm.c` 的 `dup_mmap`：把区间的复制方式改为"共享"（`copy_range` 的 `share` 传 1）。
- `kern/mm/vmm.c` 新增 `do_pgfault`：写保护缺页的处理入口，判断该页是独占还是共享，独占则就地恢复
  可写，共享则分配新页、拷贝内容、重新建立可写映射。
- `kern/mm/vmm.h`：为 `do_pgfault` 增加一行函数声明。
- `kern/trap/trap.c` 的 `trap_dispatch`：把用户态 store/load page fault 转交给 `do_pgfault`。
- 新增 `user/cowtest.c`：验证 COW 语义的用户态测试程序。

**操作要求**：你必须在项目中修改实际文件。保留现有代码：`copy_range`、`dup_mmap` 中已有逻辑不要删除，
只做必要的修改和插入。不得修改 `page_insert`、`page_remove`、`page_remove_pte`、`get_pte`、`mm_map`、
`find_vma`、`exit_mmap`、`mm_destroy` 等既有函数，不得修改 `default_pmm.c` 等无关文件。

**输出要求**：直接进行文件操作，使用下面提供的信息；以工程真实代码为准。
请注意本工程**没有定义 `true` / `false`**（`bool` 只是 `defs.h` 里的整型别名），布尔值一律写 1/0，
否则编译报 `'true' undeclared`。

[RELY]

// ================= 页表项与页 =================
#define PGSIZE 4096
#define PTE_V 0x001
#define PTE_R 0x002
#define PTE_W 0x004
#define PTE_X 0x008
#define PTE_U 0x010
static inline pte_t pte_create(uintptr_t ppn, int type);   // (ppn << 10) | PTE_V | type

// ================= 异常相关（libs/riscv.h）=================
#define CAUSE_FETCH_PAGE_FAULT  0xc
#define CAUSE_LOAD_PAGE_FAULT   0xd
#define CAUSE_STORE_PAGE_FAULT  0xf

// ================= trapframe =================
struct trapframe {
    struct pushregs gpr;
    uintptr_t status;
    uintptr_t epc;     // 出错/被中断的指令地址
    uintptr_t tval;    // 触发页错误的虚拟地址（RISC-V 的 stval）
    uintptr_t cause;
};

// ================= 数据结构 =================
struct vma_struct {
    struct mm_struct *vm_mm;
    uintptr_t vm_start, vm_end;
    uint32_t vm_flags;      // VM_READ 0x1 / VM_WRITE 0x2 / VM_EXEC 0x4 / VM_STACK 0x8
    list_entry_t list_link;
};
struct mm_struct {
    list_entry_t mmap_list;
    struct vma_struct *mmap_cache;
    pde_t *pgdir;
    int map_count;
    void *sm_priv;
    int mm_count;
    lock_t mm_lock;
};
struct Page {
    int ref;                // 引用计数，COW 的唯一判据
    uint64_t flags;
    unsigned int property;
    list_entry_t page_link;
    list_entry_t pra_page_link;
    uintptr_t pra_vaddr;
};
#define page_ref(page)      ((page)->ref)
#define page_ref_inc(page)  ((page)->ref++)
#define page_ref_dec(page)  ((page)->ref--)

// ================= 可复用函数 =================
struct vma_struct *find_vma(struct mm_struct *mm, uintptr_t addr);
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create);
int  page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm);
struct Page *pte2page(pte_t pte);
ppn_t page2ppn(struct Page *page);
void *page2kva(struct Page *page);
struct Page *alloc_page(void);
void free_page(struct Page *page);
void tlb_invalidate(pde_t *pgdir, uintptr_t la);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
// 全局：struct proc_struct *current;  PF_EXITING 定义在 proc.h
// 错误码：-E_INVAL、-E_NO_MEM
// 注意：pgfault_num 在 vmm.h 里只有 extern 声明、工程中没有定义，不要引用它，否则链接失败。

// ================= 用户态库 =================
int fork(void); int wait(void); int waitpid(int pid, int *store);
void exit(int error_code); int getpid(void);
void panic(...); void assert(x); int cprintf(const char *fmt, ...);

[GUARANTEE]
必须实现或修改的接口：
```c
// 修改
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
// 新增（vmm.c 实现，vmm.h 声明）
int do_pgfault(struct mm_struct *mm, uint32_t error_code, uintptr_t addr);
// 修改 trap.c 的 trap_dispatch，增加页错误分发
// 新增用户程序
int main(void);   // user/cowtest.c
```

你可以添加本文件内的辅助函数（建议 static），但不得改变上述接口签名，
不得修改 `page_insert` 等既有函数的实现。

[SPECIFICATION]

## copy_range（修改 share 分支）

**Pre-Condition**:
- 与现有实现相同：`to`/`from` 为页表根内核虚拟地址，`start`/`end` 页对齐且落在某个 vma 内
- `share == 1` 表示调用者希望共享而不是复制

**Post-Condition**:
- `share == 1` 时：`[start, end)` 内每个父进程有效页，在 `to` 中被映射到**同一个物理页**，且父子两侧的
  PTE 都不含 `PTE_W`；该页引用计数比调用前增加 1
- `share == 0` 时：保持现有行为

  **Case 1**:
  - `share == 1` 且父页有效：取出父 PTE 指向的物理页，算出"去掉 `PTE_W` 的权限位"（保留
    `PTE_U`/`PTE_R`/`PTE_X`），调用 `page_insert(to, 父页, la, 该权限)` 把父页装进子页表——
    `page_insert` 会自动把引用计数加 1，**不要自己再 `page_ref_inc`**。随后把**父进程的 PTE**
    也改成同样的只读权限并 `tlb_invalidate`。插入失败时返回 `-E_NO_MEM`，且不要修改父 PTE。

  **Case 2**:
  - `share == 1` 但父页无效：跳过，不建子映射。

  **Case 3**:
  - `share == 0`：走原有的深拷贝逻辑。

**Requirements**:
- 共享分支不得分配新物理页、不得 `memcpy`。
- 必须先成功 `page_insert` 到子页表、再清父进程的 `PTE_W`。
- 父子两侧都必须清 `PTE_W`。

## dup_mmap（修改为共享）

**Post-Condition**: `to` 的 vma 链表与 `from` 一一对应，但每个区间的页是**共享**而非复制。

  **Case 1**:
  - 保持现有的"先 `mm_map`、再对每个 vma 调 `copy_range`"结构，只把 `copy_range` 的最后一个参数
    由 `0` 改为 `1`。

**Requirements**: 只改实参，其余结构、加解锁、错误返回路径保持原样。

## do_pgfault（新增）

**Pre-Condition**:
- `mm` 是当前进程的 `mm_struct`，`mm->pgdir` 是当前生效的页表
- `error_code` 是触发缺页的 trap cause，`addr` 是出错的用户虚拟地址（调用者传 `tf->tval`）
- 调用时进程处于异常处理上下文，`epc` 尚未前移

**Post-Condition**:
- 返回 0 表示已处理完毕，调用者直接返回用户态重新执行原指令
- 返回非 0 表示无法处理，调用者应让当前进程退出（置 `PF_EXITING`）

  **Case 1**:
  - `mm == NULL`，或 `find_vma` 返回 NULL：返回 `-E_INVAL`。

  **Case 2**:
  - store 缺页但该 vma 不含 `VM_WRITE`：返回 `-E_INVAL`。

  **Case 3**:
  - `get_pte(mm->pgdir, addr, 1)` 返回 NULL：返回 `-E_NO_MEM`。

  **Case 4**:
  - 叶子 PTE 不含 `PTE_V`：本实验不做按需分页，返回 `-E_INVAL`。

  **Case 5**:
  - PTE 有效且 `page_ref(page) == 1`：用同样的物理页把 PTE 重新构造为"原权限位 + `PTE_W`"
    并 `tlb_invalidate`，返回 0。

  **Case 6**:
  - PTE 有效且 `page_ref(page) >= 2`：分配新物理页（失败返回 `-E_NO_MEM`）；把旧页整页内容拷贝到
    新页；从旧 PTE 取出权限位并加上 `PTE_W`，调用 `page_insert(mm->pgdir, 新页, addr, 该权限)`——
    `page_insert` 会替换旧映射并让旧页引用计数减 1。`page_insert` 失败时释放新页并返回 `-E_NO_MEM`。

**Requirements**:
- 只处理"页已映射但不可写"的写保护缺页，不负责按需分配、不负责栈自动增长。
- 不得修改 `tf->epc`。
- 共享分支不得手动对旧页 `page_ref_dec`。
- 独占分支不要调用 `page_insert`。
- 不要加锁。
- 不要引用 `pgfault_num`。

## trap.c 的页错误接入

**Post-Condition**:
- `CAUSE_STORE_PAGE_FAULT` 与 `CAUSE_LOAD_PAGE_FAULT` 被转交给
  `do_pgfault(current->mm, tf->cause, tf->tval)`
- 返回 0 时：不打印、不置 `PF_EXITING`、不改 `epc`，直接返回
- 返回非 0 时：打印 trapframe 并置 `PF_EXITING`，不得 panic

**Requirements**:
- 三个守卫缺一不可：`current != NULL`（`trap()` 在 `current == NULL` 时也会调 `trap_dispatch`）、
  `!trap_in_kernel(tf)`（内核态缺页是真 bug，不能救）、处理完 `return`（否则同一缺页又被
  `exception_handler` 当非法异常杀掉进程）。
- 页错误分支必须放在"用户态其他异常一律 `PF_EXITING`"的兜底分支之前。

## user/cowtest.c（新增用户态测试）

  - 定义 4096 字节静态缓冲区（放在 .bss），先整块写满已知图案，确保该页真实存在且可写。
  - `fork()` 后子进程修改首字节、读回校验、`exit(0)`。
  - 父进程 `wait()` 后校验自己缓冲区首字节仍是原图案。
  - 父进程再写一次首字节并读回校验（验证引用计数降为 1 后能就地恢复可写）。
  - 全部通过 `cprintf("cowtest pass.\n")` 并返回 0；失败调用 `panic`。

**Requirements**:
- 只用 `ulib.h` / `stdio.h` 提供的接口，不要假设有 `malloc`。
- 缓冲区必须是全局/静态变量，不要用栈上局部大数组。
- 输出行必须是 `cowtest pass.` 这一精确字符串（评分脚本按行匹配）。
````
