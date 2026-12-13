# Lab 6 报告草稿 —— A 部分（2413541 赖鸿毅）

> 本文件是 `report/report.md` 中由 A 撰写的章节草稿，标题层级与模板一致，C 只需按序拼接。
> 待 C 补齐的两处用 `【待 C 补：…】` 标出（`make grade` 输出、QEMU 现象截图位置）。

---

## 二、实验环境（A 对应的行）

| 成员 | AI 编程工具 | 底层模型 | 备注 |
|------|------------|---------|------|
| 2413541-赖鸿毅 | DeepSeek Harness（终端 Agent） | deepseek-flash | 负责 `kern/process/proc.c`；用 `git show lab5:code/kern/process/proc.c` 逐函数比对后回填 |

---

## 三、实验整体逻辑分析

### 2.1 本章节的逻辑主线

本章要解决的问题可以概括成一句话：**把"进程管理"和"挑哪个进程运行"这两件事拆开**。

在 lab5 里，`schedule()` 直接扫描全局 `proc_list` 找一个 `PROC_RUNNABLE` 的进程（FIFO/轮转），调度策略和进程管理代码长在一起；想换算法就得改 `sched.c`。lab6 引入 `struct sched_class`（函数指针表：`init/enqueue/dequeue/pick_next/proc_tick`）和 `struct run_queue`（就绪队列），把"策略"下沉到 `default_sched.c` / `default_sched_stride.c`，`kern/schedule/sched.c` 只剩框架：谁入队、谁被选、什么时候切。

因此本章的主线有三条，且是递进的：

1. **先把框架立起来**：`proc_struct` 增加 `rq/run_link/time_slice/lab6_run_pool/lab6_stride/lab6_priority`，时钟中断改为把节拍交给 `sched_class_proc_tick(current)`，而不是在中断里写死"时间片减一"。
2. **再用最简单的算法验证框架**：Round Robin —— 队列 + 时间片，能观察到进程交替运行，证明"框架 ↔ 算法"的接口通了。
3. **最后换一个"有策略"的算法**：Stride —— 用优先级换 CPU 时间份额，证明换算法只需要换一个文件、加一行绑定。

实验要求同时"补回 lab2/3/4/5"，这本身也是本章逻辑的一部分：调度要能观察，前提是物理内存、页表、进程、用户态系统调用都能跑，否则进程根本创建不出来、`priority` 程序也跑不到调度点。

### 2.2 功能的逐步实现

按依赖关系，实际实现顺序是：

1. **物理内存（lab2：`default_pmm.c` + `page_init`）** —— 一切分配的基础。没有它 `pmm_init()` 之后所有检查全挂，连 `boot_pgdir` 都建不出来。
2. **页表与地址空间复制（lab4/lab5：`page_insert/page_remove`、`copy_range`、`dup_mmap`、`do_pgfault`）** —— `fork` 必须复制页表；`priority` 的每个子进程都要写自己的 `acc[]`，这条路径（COW + 缺页）不通就必崩。
3. **进程管理（lab4/lab5：`alloc_proc`、`proc_init`、`kernel_thread`、`do_fork`、`load_icode`、`do_execve`、`do_exit`、`do_wait`…）** —— 有了 1、2 才能把"内核线程 → 用户进程"这条启动链走通。
4. **陷入与返回（lab3/lab5：`exception_handler`，lab6：`interrupt_handler`）** —— 时钟中断必须能进来，`ecall` 必须能分发到 `syscall()`，否则进程跑起来也不会被打断、也无法调用 `lab6_setpriority`。
5. **调度框架接入（lab6 任务一 + RR）** —— `alloc_proc` 补齐六个调度字段、时钟中断调用 `sched_class_proc_tick`，再实现 RR 的五个接口，`sched_init()` 绑定 `default_sched_class` 后，系统才真正"按时间片轮转"。
6. **Stride 与算法切换** —— 实现第二个 `sched_class`，只改 `sched_init()` 一行就把系统换成 Stride，用来验证"框架与策略解耦"这个设计目标。

这个顺序不能颠倒：3 依赖 1、2；5 依赖 3、4（没有进程就没有队列成员，没有中断就没有节拍）；6 依赖 5（先证明框架能跑，再证明能换）。

---

## 四、实验内容与实现

### 功能模块：进程控制块初始化（任务一 `alloc_proc`，含 lab4/lab5 进程管理回填）

**负责人：** 2413541-赖鸿毅

#### 需要实现/修改的函数

```c
// kern/process/proc.c
static struct proc_struct *alloc_proc(void);
int  kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
void proc_init(void);
void proc_run(struct proc_struct *proc);
void cpu_idle(void);
static int  copy_mm(uint32_t clone_flags, struct proc_struct *proc);
static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf);
int  do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
int  do_exit(int error_code);
int  do_yield(void);
int  do_kill(int pid);
int  do_wait(int pid, int *code_store);
static int  load_icode(unsigned char *binary, size_t size);
int  do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
static int  kernel_execve(const char *name, unsigned char *binary, size_t size);
static int  user_main(void *arg);
static int  init_main(void *arg);
```

#### 功能说明

本模块是 `proc.c` 的全部内容：PCB 的创建（`alloc_proc`）、内核线程与启动链（`kernel_thread`/`proc_init`）、进程复制（`copy_mm`/`copy_thread`/`do_fork`）、程序装载（`load_icode`/`do_execve`/`kernel_execve`）和生命周期收尾（`do_exit`/`do_wait`/`do_kill`/`do_yield`）。

`alloc_proc` 是 Lab 6 任务一要求"更新"的函数。它在 lab4 的字段初始化之后，额外初始化了六个与调度框架相关的字段：

```c
        // ---- lab6：调度框架相关字段，让新进程进入调度器前状态确定 ----
        proc->rq = NULL;                          // 入队前不属于任何运行队列
        list_init(&(proc->run_link));             // RR 调度用的链表结点，自指
        proc->time_slice = 0;                     // 剩余时间片，入队时重置
        skew_heap_init(&(proc->lab6_run_pool));   // Stride 用的斜堆结点
        proc->lab6_stride = 0;                    // 当前 stride
        proc->lab6_priority = 1;                  // 默认优先级
```

**为什么必须在这里初始化，而不是等入队时再说**：

- `rq` 是 `enqueue/dequeue` 判断"这个进程现在属于哪个队列"的依据，`RR_dequeue` 要写 `if (proc->rq == rq)`；若为未初始化的野指针，可能把别的队列的结点摘掉，链表直接坏掉。
- `run_link` 若不 `list_init`，它就不是"自指的空结点"；`list_add_before` 会写它的 `prev/next`，而 `dequeue` 里的 `list_del_init` 在进程从未入队时会把野指针接进链表，之后遍历会死循环。
- `time_slice` 是"剩余时间片"。调度类的入队逻辑是 `if (time_slice <= 0) time_slice = rq->max_time_slice`；如果初值是一块未清零内存里的随机正数，新进程可能连续占着 CPU 很久（时间片看起来"永不耗尽"）。
- `lab6_run_pool` 是斜堆结点，`skew_heap_merge` 会用 `parent/left/right` 做结构调整；脏指针会导致往非法地址写。
- `lab6_stride` 决定 Stride 调度里"谁先跑"，必须是确定的基准 0；`lab6_priority` 若为 0，`BIG_STRIDE / priority` 直接除零 panic。

同时，创建阶段**不**调用 `sched_class_enqueue`：进程出生时是 `PROC_UNINIT`，要等 `wakeup_proc` 把它置为 `PROC_RUNNABLE` 才允许进入就绪队列，这也是框架里 `wakeup_proc → sched_class_enqueue` 的设计。

另外三处关键实现（前序回填）：

```c
// copy_thread：子进程第一次被 switch_to 时从哪里开始跑
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;
    proc->tf->gpr.a0 = 0;                                  // 子进程从 fork 返回 0
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)proc->tf : esp;
    proc->context.ra = (uintptr_t)forkret;                  // 先执行 forkret
    proc->context.sp = (uintptr_t)(proc->tf);

// do_fork：pid 分配 + 哈希表 + 进程链表必须原子
    local_intr_save(intr_flag);
    { proc->pid = get_pid(); hash_proc(proc); set_links(proc); }
    local_intr_restore(intr_flag);
    wakeup_proc(proc);          // 这里才进调度队列

// proc_init：0 号 idleproc 沿用 boot stack，1 号 initproc 跑 init_main
    idleproc->pid = 0; idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack; idleproc->need_resched = 1;
    current = idleproc;
    pid = kernel_thread(init_main, "Hello world!!", 0);
```

#### 最终提示词

经过三轮迭代后，最终使用的提示词（回填与 Lab 6 更新分两次提交，提示词也分开）：

**第一轮（回填 lab4/lab5 进程管理，A1–A3）**

````markdown
你是 ucore(riscv64) 内核开发者。我在做 Lab 6，框架里 kern/process/proc.c 的进程管理函数被挖空，
只在 alloc_proc 的位置留了一行注释 `//lab6 function1-1 YOUR CODE update alloc_proc`。

请以 lab4/lab5 的实现为准，补回下列函数（只输出完整代码块，不解释）：
alloc_proc、kernel_thread、copy_mm、copy_thread、do_fork、do_exit、do_yield、do_kill、
do_wait、load_icode、do_execve、kernel_execve、user_main、init_main、proc_init、proc_run、cpu_idle。

硬性约束：
1. 不要修改文件里已经存在的函数（set_proc_name/get_proc_name/set_links/remove_links/get_pid/
   forkret/hash_proc/unhash_proc/find_proc/setup_kstack/put_kstack/setup_pgdir/put_pgdir/
   lab6_set_priority）和已有的 #define 宏；
2. 本轮 alloc_proc 只写 lab4 字段，不要写 rq/run_link/time_slice/lab6_*（下一轮再加）；
3. 保留原有注释；不新增全局变量；不新增文件；不改函数签名；
4. 结构与签名必须匹配框架头文件：struct proc_struct{...}（见附件）、proc.h 的声明、
   struct context 只有 ra/sp/s0~s11，pgdir 是物理地址；
5. 依赖关系要自洽：kernel_thread 调 do_fork，do_fork 调 copy_mm/copy_thread，
   init_main 调 do_wait，proc_init 调 init_main 和 kernel_thread；函数按"被调用者在前"排列；
6. init_main 结尾必须打印 "all user-mode processes have quit." 和 "init check memory pass."；
   user_main 要保留 #ifdef TEST 的 KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE) 分支。
````

**第二轮（任务一 alloc_proc 的 Lab 6 更新，A4）**

````markdown
在上面 alloc_proc 的 lab4 字段初始化之后（list_init(&(proc->hash_link)) 之后、return proc 之前），
追加 Lab 6 调度框架要求的六个字段，语义与顺序如下：
  proc->rq = NULL;                        // 所属运行队列
  list_init(&(proc->run_link));           // RR 链表结点
  proc->time_slice = 0;                   // 剩余时间片
  skew_heap_init(&(proc->lab6_run_pool)); // Stride 斜堆结点
  proc->lab6_stride = 0;
  proc->lab6_priority = 1;
约束：不要调用 sched_class_enqueue（创建阶段不入队）；不要动其他字段；
保留 `//lab6 function1-1` 注释并把 YOUR CODE 换成 2413541。
另外说明每个字段漏初始化的后果（用于实验报告）。
````

**第三轮（验证与排错，作为补充追问）**

````markdown
不要整树 make。给出只验证本文件的命令：
1) make obj/kern/process/proc.o 的期望输出与"通过"判据；
2) 说明为什么 nm obj/kern/process/proc.o 里看不到 copy_mm/copy_thread（-O2 内联）；
3) 给我 grep 形式的源码级自检命令，覆盖：函数是否齐全、lab6 注释是否保留、
   YOUR CODE 是否已替换、是否误加 sched_class_enqueue。
````

#### 实现迭代过程

本模块的实现经历了 **3 次迭代**。

---

##### 第一次迭代

**遇到的问题：**

- 问题 1：让 AI 把 17 个函数一次性全部粘到 `//lab6 function1-1` 标记处，编译出现一批 `implicit declaration of function 'setup_kstack' / 'put_pgdir' / 'hash_proc' / 'set_links'` 警告。原因：这些框架函数在文件里位于标记**之后**，把 `do_fork`/`copy_mm` 挪到标记处就变成"先使用后定义"。

**问题解决策略：**

- 针对问题 1：改提示词，明确"`alloc_proc` 放在标记处，其余 16 个函数按依赖顺序追加在文件末尾（`lab6_set_priority` 之后）"。这样框架已有的 static 函数都在前面定义好了，整块代码零前向引用、零 `implicit declaration`。

---

##### 第二次迭代

**遇到的问题：**

- 问题 1：`proc_init` 要创建 `init_main` 内核线程，但 `init_main` 写在后面，于是加了一句 `static int init_main(void *arg);` 前向声明，编译报 `'init_main' used but never defined` 警告。

**问题解决策略：**

- 针对问题 1：不再用前向声明，直接把 `proc_init` 挪到 `init_main` 之后（`do_wait → load_icode → do_execve → kernel_execve → user_main → init_main → proc_init` 的顺序天然满足所有依赖）。

---

##### 第三次迭代

**遇到的问题：**

- 问题 1：验证手段错误。用 `nm obj/kern/process/proc.o | grep copy_mm` 找不到符号，一度以为代码没写进去。真实原因是 Makefile 的 `CFLAGS` 带 `-O2`，`copy_mm`/`copy_thread` 是 `static` 且只有一个调用点，被内联进 `do_fork` 了。

**问题解决策略：**

- 针对问题 1：改用两种验证分离——**static 函数用源码定位**（`grep -n '^copy_mm(\|^copy_thread(' kern/process/proc.c`），**全局函数用符号验证**（`nm ... | grep ' T do_fork$'`），并固定成每个 commit 的验证清单。

---

**最终结果：**

经过 3 次迭代，该模块最终：

- ✅ 编译通过：`make obj/kern/process/proc.o` 返回 0，无 warning
- ✅ 符号齐全：`T do_fork / do_exit / do_yield / do_kill / do_wait / do_execve / proc_init / kernel_thread / proc_run / cpu_idle`
- ✅ Lab 6 更新到位：`alloc_proc` 六个调度字段齐全、未提前入队、`YOUR CODE` 已换学号
- ⏳ 运行级验证（`make grade`）依赖 B/C 模块，见【待 C 补：`make grade` 输出】

**关键改进点总结：**

1. 提示词里补充了**插入位置规则**（"分配函数留标记处、其余按依赖顺序追加末尾"），这是从隐式声明那轮错误里总结出来的。
2. 提示词里补充了**依赖顺序约束**（"被调用者在前"），消除了 `init_main` 前向声明。
3. 把"整树 `make`"换成"单文件 `make obj/kern/process/proc.o`"，让每个 commit 都能独立验证——因为本实验三个人的文件互有依赖，整树编译要等到 G1 才会通。

---

### 练习：调度器框架函数与调度流程（Q3/Q4/Q5）

#### Q3：`sched_init()`、`wakeup_proc()`、`schedule()` 在 lab6 中的变化

| 函数 | lab5 的实现 | lab6 的实现 | 变化的意义 |
|---|---|---|---|
| `sched_init()` | lab5 没有这个函数（`schedule()` 直接扫 `proc_list`） | 绑定 `sched_class = &default_sched_class`，给全局 `rq` 设 `max_time_slice = MAX_TIME_SLICE`，调用 `sched_class->init(rq)`，最后打印 `sched class: %s` | 调度器的"选型"集中到一处；`make grade` 就是靠这行输出判断当前用的是哪个类 |
| `wakeup_proc()` | 只把状态改成 `PROC_RUNNABLE`、清 `wait_state` | 状态变化后，若 `proc != current` 则调用 `sched_class_enqueue(proc)` | "谁进就绪队列"这件事交给调度类；lab5 里进程"可运行"但没有队列的概念 |
| `schedule()` | 遍历 `proc_list`，从当前进程之后找第一个 `PROC_RUNNABLE`，`proc_run` 切过去 | `need_resched = 0` → 如果当前仍可运行则 `sched_class_enqueue(current)`（回队尾）→ `next = sched_class_pick_next()`（空则 idle）→ `sched_class_dequeue(next)` → `proc_run(next)` | 决策完全外移：框架只说"入队/挑选/出队"，具体顺序由算法定 |

这三个函数体现了**解耦的三个方向**：`sched_init` 解耦"用哪个算法"，`wakeup_proc` 解耦"就绪集合怎么维护"，`schedule` 解耦"下一个是谁"。框架代码里没有一行涉及"时间片轮转"或"stride 最小"，因此新增算法不需要碰 `sched.c`。

#### Q4：从内核启动到调度器初始化完成的完整流程

```
kern_init()                                    [kern/init/init.c]
 ├── cons_init()                               控制台
 ├── dtb_init()                                从设备树取物理内存范围
 ├── pmm_init()                                物理内存
 │     ├── init_pmm_manager()                   pmm_manager = &default_pmm_manager
 │     │     └── cprintf("memory management: %s\n", pmm_manager->name)
 │     ├── page_init()                          建 Page 数组、空闲区交给 pmm_manager
 │     ├── check_alloc_page()                   跑 default_check()
 │     └── boot_pgdir / check_pgdir / check_boot_pgdir
 ├── pic_init() / idt_init()                   stvec = __alltraps
 ├── vmm_init()                                 check_vma_struct / check_vmm
 ├── sched_init()                               ★ 调度框架初始化
 │     ├── list_init(&timer_list)
 │     ├── sched_class = &default_sched_class   ★ 与具体算法建立关联
 │     ├── rq = &__rq; rq->max_time_slice = MAX_TIME_SLICE
 │     ├── sched_class->init(rq)                建空就绪队列（RR：run_list / Stride：斜堆）
 │     └── cprintf("sched class: %s\n", ...)    打印 RR_scheduler / stride_scheduler
 ├── proc_init()                                建 idleproc，再建 initproc(=kernel_thread(init_main))
 ├── clock_init() / intr_enable()               开时钟中断
 └── cpu_idle()                                 while(1){ if (need_resched) schedule(); }
```

`default_sched_class` 与框架的关联是**三个符号 + 一次赋值**：

1. `default_sched.h` 里 `extern struct sched_class default_sched_class;`（还有 `stride_sched_class`）；
2. `default_sched.c` 里定义这个结构体常量，把五个函数指针和 `"RR_scheduler"` 填进去；
3. `sched.c` 里 `static struct sched_class *sched_class;` 作为"当前选中的类"，`sched_class = &default_sched_class;` 完成绑定，之后所有调度操作都经由这个指针。

要换成 Stride 只需把这一行改成 `&stride_sched_class`，其余框架代码一行不动 —— 这就是"策略可插拔"的落地方式。

> 注意 `make grade` 的一个细节：注入脚本会在 `sched_init()` 末尾插入两个自测调用，也就是说这些单测**早于 `proc_init()`**、此时 `current == NULL`。所以调度类的 `init/enqueue/dequeue/pick_next/proc_tick` 都不能依赖 `current`、`proc_list` 或 `idleproc`，只能操作传入的 `rq` 和 `proc`。

#### Q5：进程调度流程与 `need_resched` 的作用

```
时钟中断（硬件按 stvec 跳到 __alltraps）
        │  SAVE_ALL 保存现场 → move a0, sp → jal trap
        ▼
trap(tf)                                          [kern/trap/trap.c]
        │  current == NULL ? trap_dispatch(tf) : 保存 current->tf 再 trap_dispatch
        ▼
trap_dispatch(tf)：cause 最高位为 1 → interrupt_handler(tf)
        ▼
interrupt_handler(tf)：case IRQ_S_TIMER           ← lab6 任务二
        │  clock_set_next_event();   // 排下一次时钟事件，保证中断持续
        │  ticks++;                  // 时钟计数（sys_gettime 用）
        │  if (current != NULL) sched_class_proc_tick(current);
        ▼
sched_class->proc_tick(rq, current)               [default_sched.c / *_stride.c]
        │  if (--proc->time_slice == 0) proc->need_resched = 1;
        │  （idleproc 由框架直接置 need_resched=1，不经过调度类）
        ▼
trap() 结尾（只在从用户态返回时检查）：
        │  if (current->flags & PF_EXITING) do_exit(-E_KILLED);
        │  if (current->need_resched) schedule();
        ▼
schedule()                                        [kern/schedule/sched.c]
        │  current->need_resched = 0;                    // 消费标志
        │  if (current->state == PROC_RUNNABLE) sched_class_enqueue(current);  // 回队尾
        │  next = sched_class_pick_next();                // RR: 队首 / Stride: stride 最小
        │  if (next == NULL) next = idleproc;
        │  next->runs++;
        │  if (next != current) { sched_class_dequeue(next); proc_run(next); }
        ▼
proc_run(next)                                     [kern/process/proc.c]
        │  current = next; lsatp(next->pgdir); flush_tlb(); switch_to(&prev->context, &next->context);
        ▼
switch_to 换内核上下文 → 目标进程从它上次的 context.ra 继续（新进程是 forkret）
```

`need_resched` 是**策略层与框架层之间的一个"延迟请求"标志**：

- **谁置位**：调度类在时间片耗尽时置位（`RR_proc_tick`/`stride_proc_tick`）；`do_yield()` 主动置位；框架对 idleproc 的 tick 直接置位。也就是"该换了"由**算法**判断。
- **何时消费**：`trap()` 在从用户态返回前统一检查并调用 `schedule()`，`schedule()` 一进来就把它清零。也就是"什么时候换"由**框架**决定。
- **为什么必须延迟**：中断处理过程中不能直接切栈（正在用当前内核栈、可能持有中断上下文相关状态），所以中断只做"记账 + 置标志"，把真正的切换推迟到 trap 返回前的统一出口。内核态被时钟打断时（`in_kernel == true`）不检查该标志，因此内核线程不可抢占，只能靠主动调用 `schedule()` 让出 CPU —— 这也是 lab6 里"主动调度 / 被动调度"的分界。
- **和入队的配合**：`schedule()` 里"若当前仍 RUNNABLE 就先入队再挑选"，保证被换下的进程不会丢；只有 `PROC_SLEEPING`/`PROC_ZOMBIE` 的进程不再回到队尾。

---

## 六、实验总结与收获（A 段：AI 协作经验，交 C 汇总）

**AI 协作开发的经验：**

1. **按 commit 切分提示词，而不是按文件切分**。一次让 AI 写"整个 `proc.c`"会得到一大坨无法定位的代码；把它拆成"进程核心 / fork / 生命周期 / lab6 字段"四次，每次都能单独编译验证，出错时错误范围只有几十行。
2. **把"插入位置"写进提示词**。本实验最容易翻车的不是算法，而是"把回填代码粘到哪个位置"——粘错就产生一串 `implicit declaration`。提示词里明确"哪个函数放标记处、其余按依赖顺序放末尾"，比事后看警告再返工便宜得多。
3. **让 AI 给验证命令，而不是只说"应该能编译"**。真正有用的是 `make obj/kern/process/proc.o` 这种"单文件、可判定"的命令；同时要问清"符号看不到是不是被内联了"，否则会把 `-O2` 内联误判成代码没写进去。
4. **对 AI 生成的"看起来对"的代码要有检查清单**：注释是否保留、`YOUR CODE` 是否替换、是否多加了不该有的调用（例如在 `alloc_proc` 里入队）、是否碰了框架已有函数。这份清单现在就是每个 commit 的验收步骤。
