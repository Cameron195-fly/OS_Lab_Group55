# Lab 6 实验报告

## 实验基本信息

| 项目 | 内容 |
|------|------|
| **实验名称** | Lab 6: 调度器框架与 Round-Robin / Stride 调度算法 |
| **小组成员** | 2413541-赖鸿毅、2412386-唐港、2412440-王朝阳 |
| **完成日期** | 2026-12-25 |

> **提交内容：** `code/` 源码、`report/report.md`、`report/screenshots/` 实机截图

### 小组分工

**练习如何分工？**

| 成员 | 负责的练习/模块 |
|------|----------------|
| 2413541-赖鸿毅 | 前序 lab4/lab5 进程管理回填（`kern/process/proc.c`）；模块一任务一 `alloc_proc`（Lab 6 六个调度字段初始化）；理解题 Q3/Q4/Q5 |
| 2412386-唐港 | 前序 lab2/lab4/lab5 内存管理回填（`default_pmm.c`、`pmm.c`、`vmm.c`）；模块三 Stride Scheduling 调度类；理解题 Q6 |
| 2412440-王朝阳 | 前序 lab3/lab4/lab5 陷入返回、系统调用、上下文切换回填（含 `trapentry.S`）；模块一任务二 `interrupt_handler`；模块二 Round Robin；Challenge1（FIFO/SJF）；调度类切换；`make grade` 与截图 |

**实验报告如何分工？**

- 2413541-赖鸿毅：三、整体逻辑与实现顺序；四、模块一 1-1 与 Q3–Q5；六.3 AI 协作经验（A 段）
- 2412386-唐港：四、模块三 Stride（含提问 1/2 与比例证明）、Q6、4.6 内存回填；六.1/6.2 知识点对照
- 2412440-王朝阳：封面与分工表；一、实验目的；二、实验环境汇总；四、模块一 1-2 / 模块二 RR / Challenge1；五、测试与验证；六.3 汇总；统稿

---

## 一、实验目的

1. 理解 ucore 的调度器框架：`struct sched_class`（五个函数指针）+ `struct run_queue` 如何把「通用调度流程」与「具体调度策略」分开，以及 `sched_init()` 如何完成绑定。
2. 掌握进程控制块与调度框架的衔接：`alloc_proc()` 中 `rq / run_link / time_slice / lab6_run_pool / lab6_stride / lab6_priority` 六个字段为什么要初始化，时钟中断如何通过 `sched_class_proc_tick(current)` 把节拍交给调度类。
3. 在框架下实现 Round Robin（时间片轮转，观察进程交替运行）与 Stride Scheduling（优先级按比例换 CPU 时间，理解 `BIG_STRIDE` 与溢出比较、斜堆优先队列），并通过改一行 `sched_init()` 完成算法切换。
4. 用 AI 辅助补回 lab2/lab3/lab4/lab5 的前序代码，掌握「设计提示词 → 生成 → 编译/运行验证 → 定位并修复」的完整迭代方法。

---

## 二、实验环境

| 成员 | AI 编程工具 | 底层模型 | 备注 |
|------|------------|---------|------|
| 2413541-赖鸿毅 | DeepSeek Harness（终端 Agent） | deepseek-flash | 负责 `kern/process/proc.c`；用 `git show lab5:code/kern/process/proc.c` 逐函数比对后回填 |
| 2412386-唐港 | DeepSeek Harness（终端 Agent） | deepseek-flash | 负责物理内存/虚拟内存回填与 Stride 调度类；回填前先用 `git show lab5:code/kern/mm/…` 与 lab6 框架逐函数比对，Stride 用四段式提示词（[PROMPT]/[RELY]/[GUARANTEE]/[SPECIFICATION]）生成 |
| 2412440-王朝阳 | TraeCode（终端 Agent） | TraeCode 内置模型 | 负责陷入/返回、系统调用、上下文切换、调度框架、RR 与 Challenge1（FIFO/SJF）；每次改动后用 `make grade` 与手工 QEMU 启动双重验证 |

三名成员使用各自机器上的工具链完成单文件验证，最终整树合并、`make grade` 与手工 QEMU 运行级验证在 C 的 WSL2 环境完成。

**B 的实测环境：** `riscv64-unknown-elf-gcc 10.2.0`（`/opt/riscv/bin`）、`qemu-system-riscv64 4.1.1`、
`python3 3.12`；本机**没有** `gdb-multiarch`，有 `riscv64-unknown-elf-gdb`，因此 `make grade`
直接执行即可，不需要额外传 `GDB=`。

**C 的实测环境（WSL2 Ubuntu 22.04）：**

- `riscv64-unknown-elf-gcc`（`/usr/bin`，带 `riscv64-unknown-elf-gdb → gdb-multiarch` 兼容包装）；
- `qemu-system-riscv64`（`/usr/local/bin` 包装脚本，把 `-device loader,file=X,addr=0x80200000` 转换为 `-kernel X`）；
- 评测命令：`make grade QEMU=qemu-system-riscv64 GDB=gdb-multiarch`；
- 手工运行：`timeout 12 qemu-system-riscv64 -machine virt -nographic -bios default -device loader,file=bin/ucore.img,addr=0x80200000`。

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

### 4.1 进程控制块初始化（任务一 `alloc_proc`，含 lab4/lab5 进程管理回填）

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
- ✅ 运行级验证（`make grade`）：RR / Stride 单测与 check output 全部 `OK`，`Total Score: 60/60`（详见第五节 5.1 与图 5-1）

**关键改进点总结：**

1. 提示词里补充了**插入位置规则**（"分配函数留标记处、其余按依赖顺序追加末尾"），这是从隐式声明那轮错误里总结出来的。
2. 提示词里补充了**依赖顺序约束**（"被调用者在前"），消除了 `init_main` 前向声明。
3. 把"整树 `make`"换成"单文件 `make obj/kern/process/proc.o`"，让每个 commit 都能独立验证——因为本实验三个人的文件互有依赖，整树编译要等到 G1 才会通。

---

### 4.2 陷入与返回、系统调用、上下文切换（lab3/lab4/lab5 回填）

**负责人：** 2412440-王朝阳

#### 需要实现/修改的函数

```c
// kern/trap/trapentry.S
    .macro SAVE_ALL
    .macro RESTORE_ALL
__alltraps:
__trapret:
forkrets:

// kern/trap/trap.c
static void interrupt_handler(struct trapframe *tf);
void exception_handler(struct trapframe *tf);
static inline void trap_dispatch(struct trapframe *tf);
void trap(struct trapframe *tf);

// kern/syscall/syscall.c
static int sys_exit(uint64_t arg[]);
static int sys_fork(uint64_t arg[]);
static int sys_wait(uint64_t arg[]);
static int sys_exec(uint64_t arg[]);
static int sys_yield(uint64_t arg[]);
static int sys_kill(uint64_t arg[]);
static int sys_getpid(uint64_t arg[]);
static int sys_putc(uint64_t arg[]);
static int sys_pgdir(uint64_t arg[]);
void syscall(void);

// kern/process/switch.S
void switch_to(struct context *from, struct context *to);
```

#### 功能说明

这一组文件是"用户进程能被时钟打断、能陷入内核、能切换栈"的基础。调度器再正确，如果陷入入口
保存/恢复现场不对、系统调用号分发不对、`switch_to` 保存的寄存器不对，进程一跑就崩。

| 文件 | 职责 | 关键实现 |
|---|---|---|
| `trapentry.S` | 陷入入口保存现场、返回前恢复现场 | `SAVE_ALL` 用 `csrrw sp, sscratch, sp` 判断来自用户态还是内核态；`RESTORE_ALL` 先恢复 `sstatus/sepc`，若 `SPP==0` 把内核栈顶写回 `sscratch`，最后才恢复 `sp`；`__alltraps` 以 `sp` 为 `tf` 参数调 `trap` |
| `trap.c` | 区分中断/异常并分发；时钟节拍交给调度类 | `interrupt_handler` 处理 `IRQ_S_TIMER`：`clock_set_next_event(); ticks++; sched_class_proc_tick(current);`；`exception_handler` 处理 `CAUSE_USER_ECALL` 与用户态缺页，其余异常用户态杀进程、内核态 panic |
| `syscall.c` | 9 个系统调用与分发器 | 调用号在 `a0`、参数在 `a1~a5`、返回值写回 `a0`；`sys_wait`/`sys_exec` 对用户指针先做 `user_mem_check` |
| `switch.S` | 内核上下文切换 | 只保存/恢复 `ra, sp, s0~s11` 共 14 个 callee-saved 字段，`ret` 跳到目标进程上次的返回点 |

**（1）`trapentry.S` 的双态返回**

`sscratch` 在本实验里承担"用户态内核栈顶指针"的角色：

- 从用户态陷入：`csrrw sp, sscratch, sp` 把 `sp`（用户栈）换进 `sscratch`，自己拿到内核栈顶；
  随后在 `SAVE_ALL` 里 `csrrw s0, sscratch, x0` 把用户 `sp` 取到 `s0` 并清空 `sscratch`，
  `s0` 写入 trapframe 的 `2*REGBYTES`（即 `gpr.sp` 槽位）。
- 从内核态陷入：`sscratch` 为 0，交换后 `sp==0`，跳到 `_restore_kernel_sp` 用 `csrr sp, sscratch`
  取回原内核栈，再保存现场。
- 返回时：先 `LOAD sstatus/sepc`；若 `SSTATUS_SPP == 0`（返回用户态），必须把**本进程内核栈顶**
  `sp + 36*REGBYTES` 写回 `sscratch`，否则下次从用户态陷入时找不到内核栈；最后才 `ld sp, 2*REGBYTES(sp)`
  恢复用户 `sp`。

顺序不能颠倒：`sp` 一旦恢复成用户栈，就再也无法从内存里读回 trapframe 中其余寄存器了。

**（2）`trap.c` 的中断/异常处理**

```c
// interrupt_handler：IRQ_S_TIMER 分支
clock_set_next_event();
ticks++;
if (current != NULL) {
    sched_class_proc_tick(current);
}
```

这里只做三件事：续上下一次时钟事件、累计 tick（`sys_gettime` 用）、把节拍交给**当前调度类**。
不直接写 `current->need_resched = 1`，也不在中断里调用 `schedule()`——何时真正切换由 `trap()`
在返回用户态前的统一出口决定（见 `if (current->need_resched) schedule();`）。

`exception_handler` 的三个分支：

- `CAUSE_USER_ECALL`：`tf->epc += 4` 跳过 `ecall` 指令（否则返回用户态后会重复执行同一条 `ecall`），
  再调 `syscall()`；
- `CAUSE_LOAD_PAGE_FAULT / CAUSE_STORE_PAGE_FAULT`：仅在用户态调用
  `do_pgfault(current->mm, tf->cause, tf->tval)`；返回 0 说明页已建立映射，直接返回用户态重试；
  失败则打印现场并置 `PF_EXITING`，由 `trap()` 的出口回收进程。内核态缺页落入通用分支直接 panic；
- 其余异常：内核态属于致命错误（`print_trapframe + panic("unexpected exception in kernel")`）；
  用户态（非法指令、除零、越界等）只打印 trapframe 并置 `PF_EXITING`，不能因为一个用户进程出错
  就让整个内核 panic。

**（3）`syscall.c` 的系统调用分发**

调用约定由 `ecall` 进入：调用号放 `a0`，最多 5 个参数按 RISC-V ABI 放 `a1~a5`，
返回值写回 `tf->gpr.a0`。

- `sys_fork`：取 `current->tf`，以 `do_fork(0, tf->gpr.sp, tf)` 复制用户栈与页表；
- `sys_wait`：`store` 非空时先 `user_mem_check(..., sizeof(int), 1)` 确认可写，否则返回 `-E_INVAL`；
- `sys_exec`：先对用户传入的文件名做 `user_mem_check(..., len, 0)`；
- 越界或空表项返回 `-E_INVAL`；`sys_pgdir` 在本版本没有 `print_pgdir()`，直接返回 0；
- `sys_gettime` 返回 `ticks * 10`，`sys_lab6_set_priority` 调用 `lab6_set_priority(priority)`
  设置 `proc->lab6_priority`，供 Stride 与 SJF 使用。

**（4）`switch.S` 的上下文切换**

```asm
switch_to:
    sd ra, 0*8(a0);  sd sp, 1*8(a0);  sd s0..s11, 2*8..13*8(a0)
    ld ra, 0*8(a1);  ld sp, 1*8(a1);  ld s0..s11, 2*8..13*8(a1)
    ret
```

`struct context` 的字段顺序是 `ra, sp, s0~s11`，偏移量必须与 `proc.h` 的声明逐个对齐。
只保存 callee-saved 寄存器是函数调用 ABI 的要求：调用 `switch_to` 的一方（`proc_run`）已经
在栈上保存了自己的 caller-saved 寄存器，而被切走的进程将来会从 `switch_to` 的 `ret` 处继续，
栈帧和返回地址必须自洽。新进程第一次被切时 `ra = forkret`，从 `forkrets` 进入 `__trapret`
「伪造」一次从中断返回，跳到用户态入口。

#### 关键问题与设计取舍

1. **为什么 `interrupt_handler` 里不直接调用 `schedule()`？**
   时钟中断可能打断内核态代码（内核栈上正有未完成的栈帧）。中断上下文只负责"记账 + 置标志"，
   把上下文切换推迟到 `trap()` 返回前的统一出口；`in_kernel == true` 时不检查 `need_resched`，
   内核线程只能通过主动调用 `schedule()` 让出 CPU，这就是"内核不可抢占"的边界。
2. **为什么 `trap()` 要先备份 `current->tf`？**
   `trap_dispatch` 期间 `syscall()`/`do_pgfault()` 等都会通过 `current->tf` 取现场；`trap()` 进入时
   把 `current->tf = tf`，返回前恢复旧的 `otf`，保证嵌套场景（例如系统调用内部再次被中断）不会
   覆盖上一层现场。
3. **为什么异常处理要区分内核态和用户态？**
   内核态异常说明内核代码本身有 bug，继续运行只会破坏更多状态，必须 panic；用户态异常（如
   `priority` 之外的非法访问测试）只需要终止出错的进程，内核与其他进程应继续运行。`make grade` 的
   输出检查里也明确要求不能出现 `user panic at .*`，而 `init check memory pass.` 说明用户进程
   全部正常退出后内存没有泄漏。
4. **`sys_wait` 的 `store` 为什么可以不检查，检查了又做什么？**
   `store` 可以是 `NULL`（调用方不关心退出码）。非空时必须确认它是本进程地址空间里可写的用户地址，
   否则恶意指针会让内核替用户进程写坏任意内存；`user_mem_check(..., 1)` 的最后一个参数 1 表示"写"。
5. **`tick` 计数为什么放在 `interrupt_handler` 而不是调度类？**
   `ticks` 是全局时钟，`sys_gettime` 和 `priority.c` 的时间统计都依赖它；调度类只关心"当前进程
   的时间片是否用完"，两者职责不同。Stride 和 RR 的 `proc_tick` 都只减 `time_slice`、到 0 置
   `need_resched`，不修改全局 `ticks`。

#### 实现迭代过程

本模块实现了 **2 轮主要迭代**，错误都与"框架里符号/数据位置"有关，而不是算法逻辑。

##### 第一次迭代

**遇到的问题：**

- 问题 1：`syscall.c` 的 `syscalls[]` 表与 `NUM_SYSCALLS` 宏原本定义在文件末尾，而要求把 9 个
  `sys_*` 实现和 `syscall()` 写在表之前，编译报 `syscalls` 未声明、`NUM_SYSCALLS` 未定义，
  以及数组长度为空的 `tentative definition` 错误。

**问题解决策略：**

- 针对问题 1：在 `syscall()` 之前加前置声明
  `static int (*syscalls[256])(uint64_t arg[]);` 与同 token 的 `NUM_SYSCALLS` 宏，让分发器先看到
  完整类型，文件末尾再保留原来的表定义。改完后 `syscall.o` 编译 0 error / 0 warning。

##### 第二次迭代

**遇到的问题：**

- 问题 1：`trapentry.S` 的 `RESTORE_ALL` 如果先恢复 `sp`，后面的寄存器就无法从 trapframe 中读取；
  如果返回用户态时忘记把内核栈顶写回 `sscratch`，下一次时钟中断时 `SAVE_ALL` 会把用户栈当成
  内核栈使用，直接崩溃。
- 问题 2：一开始在时钟中断里保留了 `print_ticks()`，导致 `priority` 运行时每 100 tick 刷屏，
  且若误把 `need_resched` 直接置 1 或调用 `schedule()`，会绕过调度类的 `proc_tick`，RR/Stride
  的时间片语义都被破坏。

**问题解决策略：**

- 针对问题 1：`RESTORE_ALL` 固定为"恢复 `sstatus/sepc` → 判断 `SPP==0` 写 `sscratch = sp + 36*REGBYTES`
  → 恢复 x1/x3~x31 → 最后恢复 x2(sp)"；用 `make grade` 的 RR/Stride 单测与启动日志验证双态返回正常。
- 针对问题 2：去掉 `print_ticks()` 调用；时钟中断只调用 `sched_class_proc_tick(current)`，由调度类
  决定是否置 `need_resched`；开始阶段加 `if (current != NULL)` 保护。

**最终结果：**

- ✅ 四个文件均编译通过，无 error / warning；
- ✅ `make grade`：`RR Scheduler: OK`、`Stride Scheduler: OK`、`check output: OK`，`Total Score: 60/60`；
- ✅ 手工 QEMU：`sched class: stride_scheduler`、`++ setup timer interrupts`、
  `init check memory pass.` 均正常出现。

---

### 4.3 Round-Robin 调度类（模块二）

**负责人：** 2412440-王朝阳

#### 需要实现/修改的函数

```c
// kern/schedule/default_sched.c
static void RR_init(struct run_queue *rq);
static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *RR_pick_next(struct run_queue *rq);
static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);

struct sched_class default_sched_class;   // name = "RR_scheduler"
```

#### 功能说明

RR（时间片轮转）用双向链表 `rq->run_list` 作为就绪队列，五个接口如下：

| 函数 | 实现 | 关键点 |
|---|---|---|
| `RR_init` | `list_init(&rq->run_list); rq->proc_num = 0; rq->max_time_slice = MAX_TIME_SLICE;` | 必须显式设置 `max_time_slice`，因为单测是 `memset` 一个局部 `run_queue` 后直接调 `init` |
| `RR_enqueue` | 断言 `run_link` 为空；`time_slice <= 0` 或大于上限时重置为 `rq->max_time_slice`；`list_add_before(&rq->run_list, &proc->run_link)` 尾插；`proc->rq = rq; rq->proc_num++` | 尾插保证按入队顺序轮转 |
| `RR_dequeue` | 断言非空、`proc_num > 0`；`list_del_init(&proc->run_link)`；`proc->rq = NULL`；`proc_num--` | `proc->rq` 是归属判据，出队必须清空 |
| `RR_pick_next` | `le = list_next(&rq->run_list)`，空队列返回 `NULL`，否则 `le2proc(le, run_link)` | 取队首，不出队，由 `schedule()` 决定是否 `dequeue` |
| `RR_proc_tick` | `time_slice > 0` 时减 1，减到 0 置 `proc->need_resched = 1` | 只记账，不调用 `schedule()` |
| `default_sched_class` | `.name = "RR_scheduler"`，5 个函数指针用指定初始化器填满 | 类名必须精确等于 `"RR_scheduler"`，否则 grade 断言失败 |

**与框架的配合（`sched.c`）：**

```c
void schedule(void) {
    local_intr_save(intr_flag);
    current->need_resched = 0;
    if (current->state == PROC_RUNNABLE) {
        sched_class_enqueue(current);      // 仍可运行则回队尾
    }
    next = sched_class_pick_next();       // 挑下一个
    if (next == NULL) next = idleproc;    // 没有就绪进程则跑 idle
    else sched_class_dequeue(next);       // 被选中的出队
    next->runs++;
    if (next != current) proc_run(next);  // 真正切换上下文
    local_intr_restore(intr_flag);
}
```

`sched_init()` 里把 `sched_class` 绑定为 `&stride_sched_class`（实验最终要求启用 Stride），
`rq->max_time_slice = MAX_TIME_SLICE;` 后再调 `sched_class->init(rq)`，最后打印
`sched class: stride_scheduler`。调度类接口不能访问 `current`、`proc_list`、`idleproc`：
`make grade` 的注入脚本在 `sched_init()` 末尾直接调用
`test_lab6_rr_scheduler()` / `test_lab6_stride_scheduler()`，此时 `proc_init()` 还没有执行，
`current == NULL`，只能操作传入的 `rq` 和 `proc`。

#### 实现迭代过程

- 第一版 `RR_enqueue` 判断 `if (proc->time_slice <= 0)` 才重置，漏了"`time_slice` 初值可能大于
  `max_time_slice`"的情况；对照 `tools/test_lab6.c` 的断言（`mock_proc.time_slice = 0`，`enqueue`
  后应等于 `MAX_TIME_SLICE`；`proc_tick` 后 `time_slice == 0 && need_resched == 1`）后补全为
  `time_slice <= 0 || time_slice > rq->max_time_slice`，并在 `init` 中补设 `max_time_slice`。
- 单测是纯数据结构测试，不依赖进程创建；`make grade` 中 `[Test RR Scheduler] PASS` 一次通过。

#### 最终结果

- ✅ `default_sched.o` 编译通过，`make grade` 中 RR 单测 10/10 通过；
- ✅ `default_sched_class` 类名、五个函数指针均满足 `test_lab6.c` 断言；
- ✅ 与 B 的 `default_sched_stride.c` 共用同一套 `sched_class` 接口，切换只改 `sched_init()` 一行。

---

### 4.4 Stride Scheduling（模块三）

**负责人：** 2412386-唐港

#### 需要实现/修改的函数

```c
// kern/schedule/default_sched_stride.c（本文件在框架里只有 6 行 #include 和一行标记）
#define BIG_STRIDE 0x7FFFFFFF

static int  proc_stride_comp_f(void *a, void *b);
static void stride_init(struct run_queue *rq);
static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *stride_pick_next(struct run_queue *rq);
static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc);

struct sched_class stride_sched_class;   // name = "stride_scheduler"
```

模块三在框架里是一整个"代码生成区"：`default_sched_stride.c` 原本只有 `#include` 和
`//lab6 function3 YOUR CODE`，六个函数、`BIG_STRIDE`、调度类对象都要从零写。这一点和 RR（模块二）
不同——RR 的 `default_sched.c` 至少留了骨架，Stride 是纯空白，所以提示词必须把"接口语义 + 数据结构 +
溢出处理 + 边界条件"一次性交代清楚。

#### 功能说明

Stride Scheduling 给每个就绪进程维护一个"调度权" `lab6_stride` 和一个步长 `pass`：

- `pass = BIG_STRIDE / priority`，与优先级成反比。优先级越高，步长越小，前进越慢，被选中的次数越多；
- 每次调度都选当前 `stride` 最小的进程；选中后把它的 `stride` 加上自己的 `pass`（一次调度只加一次）；
- 因此"谁欠 CPU 谁先跑"，长期看每个进程获得的调度次数正比于它的优先级。

落到 ucore 的调度框架上，六个函数各自的位置和职责是：

| 函数 | 职责 | 关键实现选择 |
|---|---|---|
| `proc_stride_comp_f` | 斜堆比较函数，决定谁在堆顶 | `int32_t cmp = p->lab6_stride - q->lab6_stride;`，返回 −1/0/1 |
| `stride_init` | 把 `run_queue` 初始化成空容器 | `run_list` 自指、`lab6_run_pool = NULL`、`proc_num = 0`、**`max_time_slice = MAX_TIME_SLICE`** |
| `stride_enqueue` | 进程进入就绪集合 | `priority == 0` 兜底为 1、`time_slice <= 0` 时重置、`skew_heap_insert`、`proc->rq = rq`、`proc_num++` |
| `stride_dequeue` | 进程离开就绪集合 | `skew_heap_remove` 并把新堆顶写回 `rq->lab6_run_pool`、`proc->rq = NULL`、`proc_num--` |
| `stride_pick_next` | 选出下一个要跑的进程 | 堆空返回 `NULL`；否则取堆顶进程，**在这里** `stride += BIG_STRIDE / priority` |
| `stride_proc_tick` | 时钟节拍记账 | `time_slice` 减 1，减到 0 置 `need_resched = 1`；**不调 `schedule()`、不改 stride** |

几个容易含糊的地方，这里说明清楚：

1. **为什么必须用斜堆。** 如果按"每次扫描整个运行队列取最小值"来实现，`pick_next` 是 O(n)；
   `priority.c` 里同时有 6 个进程在跑，进程数越多这个代价越明显。`libs/skew_heap.h` 提供了
   合并复杂度 O(log n)（摊还）的斜堆：`skew_heap_insert` 返回新堆顶，`skew_heap_remove` 返回删除后的
   新堆顶（删空返回 `NULL`）。因此 `run_queue` 里的 `lab6_run_pool` 就是"堆根指针"，`proc_struct`
   里的 `lab6_run_pool` 就是"结点"，两者是同一套结构的两个视角。
2. **为什么 `pick_next` 里记账而不是 `enqueue` 里记账。** stride 的语义是"每获得一次 CPU 就前进一个
   步长"。`enqueue` 发生在进程刚可运行、还没被选中的时候，在这里加就会变成"入队一次记一次"，与
   "调度一次记一次"的语义错位，长期比例整体偏移。
3. **为什么 `dequeue` 必须清 `proc->rq`。** `rq` 是"这个进程现在挂在哪个运行队列"的唯一依据。
   若出队后不清空，框架再次判断时就会拿一个悬空指针去比较，甚至对同一个结点做第二次 `skew_heap_remove`
   ——斜堆按指针摘结点，重复摘会把父子指针接到已摘除的结点上，堆结构直接坏掉。
4. **为什么 `init` 要多设一个 `max_time_slice`。** 手册给 `init` 的清单只有三项（`run_list`、
   `lab6_run_pool`、`proc_num`）。但 `make grade` 注入的单测是**自己 memset 一个局部 `run_queue`、
   直接调 `init`** 的，绕过了 `sched_init()` 里 `rq->max_time_slice = MAX_TIME_SLICE` 那一行；
   如果 `init` 不补，`max_time_slice` 就是 0，`enqueue` 会把每个进程的时间片重置成 0，
   进程一入队就被判"时间片耗尽"，行为彻底乱掉，单测也会直接断言它等于 `MAX_TIME_SLICE`。
   这是本模块最容易漏、也是唯一一个"手册没写、但必须做"的细节。

#### 关键论证一：`STRIDE_MAX − STRIDE_MIN <= PASS_MAX`（提问 1）

记 `pass_i = BIG_STRIDE / priority_i`，`PASS_MAX = max_i pass_i`。要证的是：在一次调度过程的**任意时刻**，
所有就绪进程的 stride 中，最大值与最小值之差不超过 `PASS_MAX`。

**证明（对调度步数归纳）。** 设当前就绪集合为 S，记 `max = max_{i∈S} stride_i`、`min = min_{i∈S} stride_i`。

- **基础情形**：初始时所有进程 `stride = 0`，`max − min = 0 <= PASS_MAX`，成立。
- **归纳步**：设第 k 步之前 `max − min <= PASS_MAX`。第 k 步调度器选出 `stride` 最小的进程 p，
  执行 `stride_p ← stride_p + pass_p`，其中 `pass_p <= PASS_MAX`。其余进程的 stride 不变，所以：
  - 新的最小值 `min'` 仍是原来的 `min`（p 的 stride 只增不减，其他进程都不小于 `min`）；
  - 新的最大值 `max' = max(max, min + pass_p) <= max(max, min + PASS_MAX)`。
  于是
  ```
  max' − min' <= max(max − min, PASS_MAX) <= PASS_MAX
  ```
  归纳成立。

有了这个结论，结合 `pass_p <= BIG_STRIDE`（因为 `priority >= 1`），立刻得到
**任意两个 stride 之差都不超过 BIG_STRIDE**。只要 `BIG_STRIDE < 2^31`，把这个差值解释成有符号 32 位整数
就不会发生符号翻转，于是"用 `(int32_t)(a − b)` 的符号判大小"在回绕之后依然给出与理论一致的顺序——
这就是 `proc_stride_comp_f` 里必须写 `int32_t` 而不是直接比较两个 `uint32_t` 的原因。

> **一个诚实的补充（本实验实现的边界）**：上面的归纳假设"进程集合固定"。而 ucore 里新进程的
> `lab6_stride` 初值是 0（`alloc_proc` 里设的），当老进程的 stride 已经很大时，新进程相当于"从队首插队"，
> 短期内会偏离比例（`priority.c` 只在开头 fork 出一批子进程，之后集合不变，所以观察到的是稳定比例）。
> 更严格的做法是在入队时把新进程的 stride 设为当前 `min`，或设为"当前最大 stride 减去它的 pass"。

#### 关键论证二：`BIG_STRIDE` 应该取多少（提问 2）

约束有两条，方向相反：

1. **必须小于 2^31。** 比较靠"有符号差值"完成，只有 `|a − b| <= BIG_STRIDE < 2^31` 时，
   `(int32_t)(a − b)` 的符号才与"循环序"一致。若取 `0xFFFFFFFF`，两个 stride 之差最大可达 `2^32 − 2`，
   转成 `int32_t` 后符号翻转，会选出理论上最大的那个进程，正好反了。
2. **必须足够大。** `pass = BIG_STRIDE / priority` 是整数除法。`BIG_STRIDE` 太小，不同优先级算出的
   pass 会被整除抹平（比如 `BIG_STRIDE = 10` 时 `priority = 3` 与 `4` 的 pass 都是 2、2），
   比例失真；同时 pass 太小，也会让"stride 之差"落在一个 tick 的时间粒度以下，抖动变大。

两条合起来，取满足 `BIG_STRIDE < 2^31` 的最大整数：**`0x7FFFFFFF`（2^31 − 1）**。这也正是 ucore 的取值。

> 仍存在的边界：若 `priority > BIG_STRIDE`（约 21 亿），`BIG_STRIDE / priority` 整除为 0，
> 该进程的 stride 永不前进，会永久占据 CPU。本实验用户态优先级是个位数（`priority.c` 用 1..6），
> 触不到这个边界；工程上应在 `lab6_set_priority` 里对优先级上界做钳制。

#### 关键论证三：为什么"时间片数 ∝ 优先级"

设系统长时间运行，期间进程 i 被调度了 `N_i` 次，则它的 stride 总共前进了 `N_i * pass_i`。
另一方面，由论证一，任意时刻所有进程的 stride 都被约束在宽度 `PASS_MAX` 的"窗口"内，
而调度器每次总是推进当前最小的那个，所以长期来看所有进程的 stride **以相同的平均速率前进**。
记公共的平均前进量为 `T`，则

```
N_i * pass_i ≈ T   ⇒   N_i ≈ T / pass_i = T * priority_i / BIG_STRIDE  ∝ priority_i
```

即调度次数正比于优先级。而每次被调度后，进程最多连续运行 `rq->max_time_slice` 个 tick
（`stride_proc_tick` 每次 tick 减 1，减到 0 置 `need_resched`），所以**获得的 CPU 时间 = N_i × 时间片 ∝
priority_i**。这就是"优先级越高分到的 CPU 时间越多"的定量解释，也是 `priority.c` 里
`set priority to 6/5/4/3/2/1` 之后 acc 单调递增（手册样例 `sched result: 1 1 2 2 3`）的原因。

#### 最终提示词

按实验指导书 lab0.5 给出的四段式结构撰写，一次只覆盖"模块三"这一个可独立验证的功能模块。
`[RELY]` 里的宏、结构体字段、函数签名都是从 `sched.h`、`proc.h`、`skew_heap.h`、`pmm.h` 里逐字抄的，
不是凭记忆写的。

````markdown
[PROMPT]
**任务**：修改 code/kern/schedule/default_sched_stride.c（ucore riscv64，lab6 分支），实现完整的
Stride Scheduling 调度类。该文件目前只有 6 行 #include 和一行标记 `//lab6 function3 YOUR CODE`，
你需要在这个位置写出：BIG_STRIDE 常量、斜堆比较函数、5 个调度接口（init / enqueue / dequeue /
pick_next / proc_tick），以及把 5 个接口接入调度框架的 stride_sched_class 结构体定义。
这是 lab6 功能模块三的全部内容。

**操作要求**：你必须在项目中修改真实文件，不要只展示代码。只能改这一个文件，且只允许在标记处
新增内容。不要改其他任何文件（尤其不要改 sched.c、sched.h、default_sched.c、default_sched.h、
proc.h、skew_heap.h）。不要新增文件、不要新增全局变量（stride_sched_class 本身就是全局对象，
是必须的）。不要改函数签名。文件必须保持 LF 换行。
把标记行 `//lab6 function3 YOUR CODE` 改成 `//lab6 function3 2412386`（学号必须替换，注释必须保留）。

**输出要求**：直接进行文件操作。所有内容写在第 8 行标记之后。代码里要写清"为什么"的注释
（报告要用）：stride 与 pass 的语义、为什么在 pick_next 里累加、为什么用 (int) 相减比较、
斜堆插入/删除与 rq->lab6_run_pool 的一致性。给出边界处理与断言。

[RELY]
// ---- 调度类与运行队列（kern/schedule/sched.h，逐字）----
#define MAX_TIME_SLICE 5

struct sched_class
{
    const char *name;
    void (*init)(struct run_queue *rq);
    void (*enqueue)(struct run_queue *rq, struct proc_struct *proc);
    void (*dequeue)(struct run_queue *rq, struct proc_struct *proc);
    struct proc_struct *(*pick_next)(struct run_queue *rq);
    void (*proc_tick)(struct run_queue *rq, struct proc_struct *proc);
};

struct run_queue
{
    list_entry_t run_list;
    unsigned int proc_num;
    int max_time_slice;
    // For lab6 only
    skew_heap_entry_t *lab6_run_pool;
};

// ---- 进程控制块（kern/process/proc.h，逐字，仅列相关字段）----
struct proc_struct
{
    ...
    int pid;
    int runs;
    volatile bool need_resched;
    ...
    struct run_queue *rq;                   // 该进程当前所属的运行队列，未入队时为 NULL
    list_entry_t run_link;                  // RR 调度用的链表结点
    int time_slice;                         // 剩余时间片
    skew_heap_entry_t lab6_run_pool;        // Stride 用的斜堆结点
    uint32_t lab6_stride;                   // 当前 stride（越小越先被调度）
    uint32_t lab6_priority;                 // 优先级（越大分到的 CPU 时间越多）
};

#define le2proc(le, member)  to_struct((le), struct proc_struct, member)

// ---- 优先队列（libs/skew_heap.h，逐字）----
typedef struct skew_heap_entry {
     struct skew_heap_entry *parent, *left, *right;
} skew_heap_entry_t;

typedef int (*compare_f)(void *a, void *b);

static inline void skew_heap_init(skew_heap_entry_t *a);
static inline skew_heap_entry_t *skew_heap_insert(skew_heap_entry_t *a, skew_heap_entry_t *b, compare_f comp);
static inline skew_heap_entry_t *skew_heap_remove(skew_heap_entry_t *a, skew_heap_entry_t *b, compare_f comp);
// 约定：comp(x, y) 返回 -1 表示 x 的优先级更高（即 x 应作为堆顶）。
// skew_heap_insert 返回合并后的新堆顶；skew_heap_remove 返回删除 b 之后的新堆顶（空则返回 NULL）。
// 注意 skew_heap_insert 内部会先对 b 调 skew_heap_init，所以入队时不需要自己再 init 一次。

// ---- 本文件已有的内容（第 1-6 行，不要动）----
// #include <defs.h> <list.h> <proc.h> <assert.h> <default_sched.h> <stdio.h>
// 其中 default_sched.h 已经 #include <sched.h>，sched.h 又 #include <skew_heap.h>，
// 所以 skew_heap_* / MAX_TIME_SLICE / struct sched_class 都可以直接用，不要重复 include。

// ---- 框架里已有的相关事实（不要自己实现，也不要去改）----
// default_sched.h 已声明 extern struct sched_class default_sched_class; 和 stride_sched_class;
// 调度框架 sched.c 会在 sched_init() 里 cprintf("sched class: %s\n", sched_class->name)，
// 评分脚本靠这行输出判断当前用的是哪个调度类；
// 评分脚本注入的单测在 sched_init() 末尾执行，**早于 proc_init()**，因此此刻 current == NULL、
// proc_list 为空、idleproc 还未创建 —— 调度类里绝对不能访问 current / proc_list / idleproc。

[GUARANTEE]
必须实现或修改的接口（签名必须与下面完全一致，5 个函数都是 static，最后一个是全局对象）：

#define BIG_STRIDE 0x7FFFFFFF

static int proc_stride_comp_f(void *a, void *b);
static void stride_init(struct run_queue *rq);
static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *stride_pick_next(struct run_queue *rq);
static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc);
struct sched_class stride_sched_class;

你可以根据需要添加：
- 辅助函数（建议设为 static，且只在本文件用）
- 内部使用的宏定义 / 局部变量

**明确禁止**：不要写 `#if USE_SKEW_HEAP ... #else ... #endif` 这种条件编译。本框架里
USE_SKEW_HEAP 这个宏根本不存在，未定义时条件为假，你会不小心编出链表版本的半成品，
导致单测断言全部失败。**直接按斜堆实现，一条路径到底。**

[SPECIFICATION]
## BIG_STRIDE
**Pre-Condition**: stride 是无符号 32 位整数，会随每次调度不断累加、最终溢出。
**Post-Condition**: 取 0x7FFFFFFF（2^31 − 1）。
  **Case 1**: 取 0xFFFFFFFF 是错的 —— 两个 stride 之差可能达到 0xFFFFFFFE，转成 int32_t 后符号翻转，
              比较结果与理论相反，会选错进程。正确取值必须满足 BIG_STRIDE < 2^31。
  **Case 2**: 也要足够大，保证 `BIG_STRIDE / priority` 对不同优先级仍能区分。
**Requirements**: 用 `#define BIG_STRIDE 0x7FFFFFFF`，不要用 `1 << 31`（那是有符号溢出）。

## proc_stride_comp_f
**Pre-Condition**: a、b 分别是指向两个进程 `lab6_run_pool` 字段的指针。
**Post-Condition**: 按 stride 的"循环序"比较：a 更小返回 -1，相等返回 0，a 更大返回 1。
  **Case 1**: 差值转 int32_t 后为负 —— 返回 -1。
  **Case 2**: 为零 —— 返回 0。
  **Case 3**: 为正 —— 返回 1。
**Requirements**: 必须先把差值存入 int32_t 局部变量再判符号，**不能直接比较两个 uint32_t**；
也不要直接 return 原始差值 —— 斜堆只认 -1 / 0 / 1 三态语义。

## stride_init
**Pre-Condition**: rq 可能是一块刚 memset 清零的内存（框架与单测都这样传进来），其中 max_time_slice 为 0。
**Post-Condition**: 链表头自指、斜堆根为空、进程计数为 0、max_time_slice 被设为框架上限。
  **Case 1**: 无条件执行 —— list_init(&rq->run_list)；rq->lab6_run_pool = NULL；rq->proc_num = 0；
              rq->max_time_slice = MAX_TIME_SLICE。
**Requirements**: 必须补上 rq->max_time_slice = MAX_TIME_SLICE（手册只提前三项，单测会断言这一项）。

## stride_enqueue
**Pre-Condition**: proc 是新进入就绪状态的进程，其 lab6_run_pool 已被初始化过。
**Post-Condition**: proc 入堆、rq->lab6_run_pool 更新为新堆顶、时间片被重置、proc->rq = rq、proc_num + 1。
  **Case 1**: lab6_priority 为 0 —— 兜底改成 1（避免 pick_next 除零）。
  **Case 2**: time_slice <= 0 —— 重置为 rq->max_time_slice。
  **Case 3**: time_slice > rq->max_time_slice —— 也夹到 rq->max_time_slice。
  **Case 4**: 正常剩余时间片 —— 保持不变。
**Requirements**: 不要手动调 skew_heap_init（insert 内部会做，手动清父子指针会破坏堆）。

## stride_dequeue
**Pre-Condition**: proc 当前在该运行队列的斜堆中，rq->proc_num >= 1。
**Post-Condition**: 结点被摘除，rq->lab6_run_pool 更新为新堆顶（删空为 NULL），proc->rq = NULL，proc_num − 1。
  **Case 1**: 堆中还有其它进程 —— 新堆顶写回 rq->lab6_run_pool。
  **Case 2**: 堆中只剩这一个 —— 写回 NULL。
**Requirements**: 必须把 proc->rq 置为 NULL；先断言 rq->proc_num > 0，防止重复出队把计数减成负数。

## stride_pick_next
**Pre-Condition**: rq 的斜堆可能为空。
**Post-Condition**: 返回 stride 最小的进程，并在返回前把它的 stride 按 BIG_STRIDE/priority 推进；堆空返回 NULL。
  **Case 1**: lab6_run_pool == NULL —— 返回 NULL。
  **Case 2**: 堆非空 —— le2proc 取堆顶；priority 为 0 时 stride += BIG_STRIDE，否则 stride += BIG_STRIDE / priority。
**Requirements**: 累加**必须发生在 pick_next 里**，不能放到 enqueue（单测在 pick_next 之后立刻断言 stride > 0）；
本函数只做"选 + 记账"，不要从堆里删除该进程。

## stride_proc_tick
**Pre-Condition**: 每次时钟中断，框架把当前进程交给该函数。
**Post-Condition**: 剩余时间片减 1；减到 0 置 need_resched。
  **Case 1**: time_slice > 0 —— 减 1，减完为 0 则置 need_resched。
  **Case 2**: time_slice 已为 0 或负 —— 直接置 need_resched。
**Requirements**: 绝对不能调用 schedule()；也不要在这里改 stride（stride 只在 pick_next 里推进）。

## stride_sched_class
**Pre-Condition**: 上面 5 个函数与 BIG_STRIDE 都已定义。
**Post-Condition**: 定义全局调度类对象，绑定 5 个函数指针与类名。
  **Case 1**: name 必须逐字等于 "stride_scheduler"（单测有 strcmp 直接比对，启动输出也靠它）。
  **Case 2**: 用 `.成员 = 函数名` 的指定初始化器，5 个函数指针一个都不能缺。
**Requirements**: 必须是全局对象（不要 static），default_sched.h 里已 extern 声明。
````

#### 实现迭代过程

**先说结论**：模块三的代码**一次编译通过（0 error / 0 warning）**，没有出现"生成 → 编译失败 → 改提示词
→ 重新生成"的返工。迭代发生在**提示词设计阶段**，而不是代码返工阶段——这本身就是本实验
"提示词即需求规格"的体现：把错误在写规格时就排除掉，比事后看编译器报错再返工便宜得多。

**真实踩到的两个工程问题（不是代码 bug，但都影响了判断）：**

1. **构建判定误判。** 第一次执行 `make obj/kern/mm/default_pmm.o` 的输出是
   `make: 'obj/kern/mm/default_pmm.o' is up to date.`，看起来像"没有编译"，实际是 AI 已经编译过一次、
   产物的 mtime 比源码新，make 跳过了。解决办法：**验证一律先删产物再编**——
   `rm -f obj/kern/mm/default_pmm.o && make obj/kern/mm/default_pmm.o`，看到 `+ cc kern/mm/default_pmm.c`
   才算真的编过。这条后来固定成每个 commit 的验收动作。
2. **标记行号会漂移。** `pmm.c` 里三处标记原本在 90 / 322 / 324 行，`page_init` 那块插入之后，
   后两处被推到了 391 / 438 行。所以验收命令不能写死行号，要按内容查：
   `grep -n '请补充你在lab' kern/mm/pmm.c`，看到三条就说明框架标记都还在、没被覆盖。

**五个"如果提示词不写死就一定会犯"的错误**（都在提示词里用 [SPECIFICATION] 的 Case 前置约束掉了，
下表左边是没约束时的表现，用于说明为什么规格要写到这个粒度）：

| 若不加约束会出现的错误 | 根因 | 提示词里对应的约束 |
|---|---|---|
| `init` 漏设 `max_time_slice` → 单测挂 | 手册只列了三项，单测却是 memset 后直接调 `init`，绕过了 `sched_init()` 里那行赋值 | "必须补上 `rq->max_time_slice = MAX_TIME_SLICE`，单测会断言它" |
| 在 `enqueue` 里加 stride → `[Test Stride Scheduler]` 断言 `stride > 0` 失败、比例偏移 | 把"一次调度记一次"错做成"一次入队记一次" | "累加必须发生在 `pick_next` 里，不能放到 `enqueue`" |
| 直接比较 `uint32_t` 或返回原始差值 → 回绕后选错进程 | 斜堆只认 -1/0/1，且无符号比较在溢出后反向 | "必须先存 `int32_t` 再判符号，显式返回三态" |
| `dequeue` 不清 `proc->rq` → 重复出队、堆自环 | `rq` 是归属判据，悬空指针会让同一个结点被摘两次 | "必须 `proc->rq = NULL`，并断言 `proc_num > 0`" |
| 写 `#if USE_SKEW_HEAP` 条件编译 → 编出链表版半成品 | 该宏在框架里**不存在**，未定义即取 `#else` 分支 | "明确禁止条件编译，直接按斜堆一条路径实现" |

**验证分层（对应三个门）：**

- 单文件级（每个 commit 都能独立过）：`rm -f obj/… && make obj/kern/schedule/default_sched_stride.o`
  → `+ cc` 且无 warning；再 `grep -n 'stride_scheduler'`、`grep -n 'BIG_STRIDE'`、
  `grep -n 'lab6 function3'`（标记在、学号已换）、`grep -n 'USE_SKEW_HEAP'`（应无输出）。
- 整树级（G1）：`make -k -j4` 只剩队友文件上的错误，自己文件 0 error。
- 运行级（G2，需 C 完成 RR + `interrupt_handler` + `sched_init` 切类）：
  `make grade` → `[Test Stride Scheduler] PASS`、`Total Score: 60/60`；启动打印
  `sched class: stride_scheduler`；`make build-priority` 后 `sched result: 1 1 2 2 3`、acc 单调递增。

运行级实测结果（C 合并整树后执行，详见第五节）：

```
lab6 injection complete
priority: (3.2s)
-check result:  -RR Scheduler: OK
-Stride Scheduler: OK
-check output: OK
Total Score: 60/60
```

`make build-priority` 后手工 QEMU 运行 `priority`：启动输出 `sched class: stride_scheduler`，子进程累计运行时间随优先级从低到高单调递增（约 34 万 → 136 万）；`sched result` 实测为 `1 2 2 3 4` / `1 1 2 2 3` / `1 2 3 4 4`（受整数取整与 tick 粒度影响小幅波动，但单调不减），`init check memory pass.`。实拍截图见第五节图 5-1、图 5-2。

**最终结果：**

- ✅ `default_sched_stride.c` 从空文件补成 165 行，6 个函数 + `BIG_STRIDE` + `stride_sched_class` 齐全
- ✅ `//lab6 function3` 标记保留，`YOUR CODE` 已替换为 `2412386`
- ✅ 编译 0 error 0 warning；未引入任何对 `current` / `proc_list` / `idleproc` 的依赖
- ✅ 运行级验证通过：`make grade` 60/60，`sched class: stride_scheduler`，`init check memory pass.`，详见第五节与图 5-1、图 5-2

#### 与 RR 的对照（同一套接口、两种策略）

| 接口 | RR（模块二） | Stride（模块三） |
|---|---|---|
| 容器 | `run_list`：双向链表，FIFO | `lab6_run_pool`：斜堆，按 stride 排序 |
| `enqueue` | 尾插 `list_add_before(&rq->run_list, …)` | `skew_heap_insert` |
| `dequeue` | `list_del_init` + 清 `proc->rq` | `skew_heap_remove` + 清 `proc->rq` |
| `pick_next` | 取队首，不记账 | 取堆顶，**并用 pass 推进 stride** |
| `proc_tick` | 时间片减到 0 置 `need_resched` | 同 RR |
| 切换代价 | 改 `sched_init` 一行 | 同一行（只改指向哪个类） |

---

### 4.5 挑战任务：FIFO / SJF 调度类（Challenge1）

**负责人：** 2412440-王朝阳

#### 需要实现/修改的函数

```c
// kern/schedule/fs_sched.c（新增文件，Makefile 的 KSRCDIR 已包含 kern/schedule，自动参与编译）
static void FIFO_init / FIFO_enqueue / FIFO_dequeue / FIFO_proc_tick(...);
static struct proc_struct *FIFO_pick_next(struct run_queue *rq);
struct sched_class FIFO_sched_class;      // name = "FIFO_scheduler"

static void SJF_init / SJF_enqueue / SJF_dequeue / SJF_proc_tick(...);
static struct proc_struct *SJF_pick_next(struct run_queue *rq);
struct sched_class SJF_sched_class;       // name = "SJF_scheduler"
```

#### 功能说明

两个类都复用 `run_queue` 的 `run_list`（双向链表）作为就绪队列，默认**不启用**，需要对比实验时把
`sched_init()` 里的 `sched_class` 改为 `&FIFO_sched_class` 或 `&SJF_sched_class` 即可，其余框架代码不动。

- **FIFO（先来先服务，非抢占）**：`enqueue` 尾插，`pick_next` 取队首；`proc_tick` 只递减时间片，
  **不置 `need_resched`**，进程一直运行到主动 `yield`、`exit` 或阻塞，符合"非抢占"的语义。
- **SJF（短作业优先，非抢占）**：本实验没有"预计执行时间"字段，用 `proc->lab6_priority` 表示预估
  长度，约定**数值越小代表预计运行时间越短**；`SJF_pick_next` 线性遍历就绪队列选出
  `lab6_priority` 最小的进程，相等时用"严格小于"保留先入队者（FIFO 打破平局）；
  `SJF_enqueue` 对 `lab6_priority == 0` 兜底为 1；`proc_tick` 同样不置 `need_resched`，
  只在当前进程主动让出后重新挑最短作业。
- 两个类的 `init` 都设置 `max_time_slice = MAX_TIME_SLICE`、`proc_num = 0`、`list_init(&rq->run_list)`；
  `dequeue` 都做 `list_del_init`、清 `proc->rq`、`proc_num--`，与 RR 保持同样的资源不变量。

#### 设计取舍

SJF 选择线性扫描 O(n) 而不是维护有序队列，是为了保持 Challenge1 代码简洁、不引入额外数据结构；
`priority.c` 这样的进程数量（个位数）下代价可以忽略。`lab6_priority` 的本意是"优先级越大分到越多
CPU"（Stride 用），SJF 里把它解释成"预计长度"是一种复用约定，因此只用于挑战对比，不改变默认调度类。

---

### 4.6 前序内存回填（lab2 / lab4 / lab5，B 负责部分）

lab6 的 `code/` 是从 lab2/4/5 挖空后的框架（孤儿根提交），标有 `//lab2`、`//lab4`、`//lab5` 的位置
必须把此前实验的实现搬回来，否则 `pmm_init()` 之后的检查全挂，进程根本创建不出来，调度也就无从观察。
B 负责的四处如下（每一处都是先 `git show lab5:code/kern/mm/…` 与框架逐函数比对，再按标记插入）：

| 标记 | 文件 | 回填内容 | 验证输出 |
|---|---|---|---|
| `//lab2` | `mm/default_pmm.c` | `free_area` + `list_init/nr_free` 宏 + `default_init/init_memmap/alloc_pages/free_pages/nr_free_pages` + `default_pmm_manager` | `memory management: default_pmm_manager`、`check_alloc_page() succeeded!` |
| `//lab2` | `mm/pmm.c` | `page_init()`：DTB 探测 → 描述符数组布局 → 空闲区交给 pmm_manager | `check_pgdir() succeeded!`、`check_boot_pgdir() succeeded!` |
| `//lab4` | `mm/pmm.c` | `page_insert()` / `page_remove()` | 同上（`check_pgdir` 里大量 `page_ref` 断言） |
| `//lab5` | `mm/pmm.c` | `copy_range(to, from, start, end, share)` | 同上 |
| `//lab5` | `mm/vmm.c` | `dup_mmap()` / `do_pgfault()`（+ `vmm.h` 一行原型） | `check_vma_struct() succeeded!`、`check_vmm() succeeded.` |

回填里真正需要"想清楚"而不是"抄一遍"的三点：

1. **`default_pmm_manager` 必须定义在文件末尾。** 它引用 `basic_check` / `default_check` 这两个在文件后半段
   才定义的 `static` 函数；放在标记处（文件开头）会报 `implicit declaration`，编译器随后还会抱怨
   `used but never defined`。所以"5 个接口插标记处、manager 追加末尾"是硬性位置规则。
2. **`page_init` 必须插在 `//lab2` 标记处而不是文件末尾。** 它在第 144 行被 `pmm_init()` 调用，
   插到文件尾就是"先使用后定义"，留下 `implicit declaration of 'page_init'` 警告。
3. **COW 是四处配套的，缺一处 `fork` 后就崩。** `dup_mmap` 必须给 `copy_range` 传 `share = 1`
   → `copy_range` 的 share 分支只给子映射 `PTE_U|PTE_R|PTE_X` 并把父侧 `PTE_W` 清掉 →
   `do_pgfault` 只接 `CAUSE_STORE_PAGE_FAULT`，按 `page_ref` 判"独占就地恢复 / 共享复制新页" →
   `exception_handler`（队友负责）把页错误路由到 `do_pgfault`。`priority.c` 的每个子进程都要写自己的
   `acc[]`，必然触发这条路径，任何一处不配套都会立刻表现为 `user panic`。

另一个实现细节：`page_insert` 里写页表项用 `pte_create(page2ppn(page), perm)` 而不是
`pte_create(page2ppn(page), perm | PTE_V)` —— `pte_create` 内部已经补了 `PTE_V`，重复 OR 不会错，
但容易让人误以为权限位要自己补，读代码时容易看漏。

---

### 4.7 练习：调度器框架函数与调度流程（Q3/Q4/Q5）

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

### 4.8 练习：调度算法切换机制（Q6）

**问题**：添加一个新的调度算法（如 Stride）需要修改哪些代码？当前框架为什么便于切换？

**需要改的只有三处，其中两处还是"新增"而不是"修改"：**

1. **新增一个调度类的实现文件**：`kern/schedule/default_sched_stride.c`，把 `init / enqueue / dequeue /
   pick_next / proc_tick` 五个函数指针和类名填进一个 `struct sched_class`。Makefile 的 `KSRCDIR`
   已经包含 `kern/schedule`，新文件自动参与编译，不需要改 Makefile。
2. **一次 extern 声明**：`kern/schedule/default_sched.h` 里声明 `extern struct sched_class stride_sched_class;`
   —— 框架已经预置了这一行（和 `default_sched_class` 一起），所以实际不需要动。
3. **改 `sched_init()` 里的绑定，一行**：把 `sched_class = &default_sched_class;` 改成
   `sched_class = &stride_sched_class;`。这一行决定了"这次启动用哪个算法"。

除此之外，`sched.c` 的框架代码、`proc.c`、`trap.c` 一行都不用动。

**为什么框架能做到"只改一行"** —— 解耦发生在三个层次：

1. **接口层**：`struct sched_class` 是一张函数指针表，框架只认"有 init/enqueue/dequeue/pick_next/proc_tick
   这五个操作"，不认"是 RR 还是 Stride"。`sched.c` 里的 `sched_class_enqueue` / `sched_class_dequeue` /
   `sched_class_pick_next` / `sched_class_proc_tick` 四个包装函数是唯一的出入口，
   框架里没有一行代码提到"时间片轮转"或"stride 最小"。
2. **数据层**：`struct run_queue` 同时预留了 `run_list`（链表，给 RR）和 `lab6_run_pool`（斜堆根，给 Stride）。
   调度类用哪个容器由自己决定，框架只负责在 `sched_init()` 里把这个 `rq` 交给调度类的 `init`。
   这就是"策略拥有自己的数据结构"——换算法不需要换框架的状态表示。
3. **绑定层**：`sched_init()` 里那一次指针赋值 + 一行 `cprintf("sched class: %s\n", sched_class->name)`。
   前者决定用哪个类，后者是**可观测性**：`make grade` 就是 grep 这一行判断当前跑的是
   `RR_scheduler` 还是 `stride_scheduler`。

**这也是"加 Stride 只动 3 处"的深层原因**：调度框架交出的是"控制权"（什么时候入队、什么时候挑、
什么时候切），具体算法交出的是"决策"（挑谁）。两者之间只通过 `struct sched_class` 的五个函数指针和
`struct run_queue` 的共享状态通信。所以新增算法的成本是"实现一个类"，而不是"改造调度器"。

**一个容易忽略的耦合点（也是单测能测两个类的原因）**：`make grade` 的注入脚本会在 `sched_init()`
末尾插入 `test_lab6_rr_scheduler()` 和 `test_lab6_stride_scheduler()` 两个自测调用，
它们**直接引用两个类的符号**（`default_sched_class`、`stride_sched_class`），而不是通过
`sched_class` 指针。也就是说：即使 `sched_init` 已经切到 Stride，RR 的类对象依然被链接进去、依然被测。
这从侧面证明了"两个算法是并列的类，不是互相替换的代码"——切换只是换指针，不是换实现。

---

## 五、实验结果与测试

### 5.1 `make grade`：60/60

命令：`make grade QEMU=qemu-system-riscv64 GDB=gdb-multiarch`

```
lab6 injection complete
priority: (3.2s)
-check result:  -RR Scheduler: OK
-Stride Scheduler: OK
-check output: OK
Total Score: 60/60
```

评分构成：RR 单测 10 分（`[Test RR Scheduler] PASS`）+ Stride 单测 10 分
（`[Test Stride Scheduler] PASS`）+ `priority` 输出正则 30 分（`kernel_execve: pid = 2, name = "priority".`、
`main: fork ok,now need to wait pids.`、`set priority to 5..1`、`all user-mode processes have quit.`、
`init check memory pass.`、且不出现 `user panic at .*`）+ 启动/内存检查输出 10 分
（`memory management: default_pmm_manager`、`check_alloc_page() succeeded!`、`check_pgdir() succeeded!`、
`check_boot_pgdir() succeeded!`、`kmalloc_init() succeeded!`、`check_vma_struct() succeeded!`、
`check_vmm() succeeded.`、`++ setup timer interrupts`）。

![图 5-1 make grade 60/60 实机截图](screenshots/screenshot-1-make-grade-60.png)

*图 5-1：`make grade` 实机运行截图（RR/Stride 单测 OK、check output OK、Total Score: 60/60）；原始日志见 `lab6-grade.log`。*

### 5.2 手工 QEMU 启动检查

`make build-priority` 后执行 QEMU，关键输出：

```
memory management: default_pmm_manager
check_alloc_page() succeeded!
check_pgdir() succeeded!
check_boot_pgdir() succeeded!
check_vma_struct() succeeded!
check_vmm() succeeded.
sched class: stride_scheduler
++ setup timer interrupts
kernel_execve: pid = 2, name = "priority".
set priority to 6
main: fork ok,now need to wait pids.
set priority to 5 / 4 / 3 / 2 / 1
...
main: wait pids over
sched result: 1 1 2 2 3
all user-mode processes have quit.
init check memory pass.
kernel panic at kern/process/proc.c:535:
    initproc exit.
```

说明：

- `sched class: stride_scheduler` 说明 `sched_init()` 正确绑定到 B 实现的 Stride 类；
- `++ setup timer interrupts` 说明时钟中断已开启，`trapentry.S` / `interrupt_handler` 路径生效；
- `init check memory pass.` 说明所有用户进程退出后内存检查通过；
- 最后的 `kernel panic ... initproc exit.` 是 `init_main` 返回后框架主动触发的预期提示，不是故障。

### 5.3 `priority` 用户态调度测试

同一份镜像多次运行的 `sched result` 与子进程累计时间：

| 运行 | 子进程 acc（pid 3 → pid 7） | `sched result` |
|---|---|---|
| 第 1 次 | 340000 / 568000 / 832000 / 1112000 / 1364000 | `1 2 2 3 4` |
| 第 2 次 | 456000 / 680000 / 896000 / 1100000 / 1340000 | `1 1 2 2 3` |
| 第 3 次 | 440000 / 672000 / 912000 / 1116000 / 1364000 | `1 2 3 4 4` |

- 5 个子进程的累计运行时间随优先级从低到高单调递增（约 34 万 → 136 万），证明 Stride 按
  `pass = BIG_STRIDE / priority` 分配 CPU 时间；
- `sched result` 是把各进程 acc 归一化后的整数比例。由于只统计约 2010 个 tick、且存在
  整数取整和 `time_slice` 粒度影响，结果会在 `1 2 2 3 4` / `1 2 3 4 4` / `1 1 2 2 3` 之间小幅波动，
  但始终随优先级单调不减，属于正常现象；`grade.sh` 对 `sched result` 也不做精确序列匹配；
- 作为对照：若 `sched_init()` 没有切到 `stride_sched_class`（仍用 RR），各进程优先级相同，
  `sched result` 会接近 `1 1 1 1 1`，因此本结果也反证了算法切换生效。

![图 5-2 priority 用户态调度测试实机截图](screenshots/screenshot-2-stride-priority.png)

*图 5-2：手工 QEMU 运行 `priority` 测试实机截图（`sched class: stride_scheduler`、各子进程累计时间递增、`sched result` 与 `init check memory pass.`）；原始运行日志见 `lab6-priority.log` 等。*

### 5.4 挑战任务编译验证

`kern/schedule/fs_sched.c` 随工程一起编译生成 `obj/kern/schedule/fs_sched.o`，无 error / warning；
默认 `sched_init()` 仍绑定 `stride_sched_class`，因此不影响上述 60/60 评分。需要对比时改一行绑定即可。

---

## 六、实验总结与收获

### 6.1 实验知识点 ↔ OS 原理知识点

| 本实验的具体机制 | 对应的 OS 原理知识点 | 二者的关系与差异 |
|---|---|---|
| `struct sched_class` + 五个函数指针 | 调度器的"策略与机制分离"、可插拔调度类 | 原理上讲"调度策略可替换"，ucore 用函数指针表把这句话落成了一个具体数据结构；Linux 的 `struct sched_class` 思想相同，但多了 `task_fork`、`task_dead`、`select_task_rq` 等钩子和 SMP/组调度接口 |
| `lab6_stride` / `pass` / `BIG_STRIDE` | Stride Scheduling（Waldspurger & Weihl, 1994）、比例份额调度（proportional-share） | 原理给出"按票分配"的抽象（lottery/stride/CFS 都属于这一族）；本实验是它在单核、无睡眠、无组调度的最小实现，且用整数整除近似 |
| 斜堆优先队列 | 优先队列 / 堆 / 数据结构与调度性能 | 原理只讲"取最小可用堆"，本实验进一步要求"能在 O(log n) 删除任意结点"——`skew_heap_remove` 按指针摘结点，这正是"调度器既要插又要删"的实际需求 |
| `time_slice` + `proc_tick` + `need_resched` | 时间片轮转、可抢占内核、延迟调度 | 原理说"时钟中断驱动抢占"；本实验把它拆成三步：中断只记账（`proc_tick` 减时间片）、置标志（`need_resched`）、在 trap 返回前的统一出口才真正切（`schedule`）。这就是"中断上下文不能直接切栈"的工程化表达 |
| `run_queue` / `proc->rq` | 就绪队列、进程状态机 | 原理的"就绪队列"是个集合概念；本实验里它是"每个进程有一个归属指针 + 队列有计数"的双向约定，`proc->rq` 就是这条约定的锚点 |
| `page_ref` + COW（`copy_range` / `do_pgfault`） | 写时复制、缺页异常处理、共享页的引用计数 | 原理把 COW 讲成"fork 时不复制、写时再复制"一句话；本实验要求四处严格配套（`dup_mmap` 的 share、`copy_range` 的只读、`do_pgfault` 的 ref 判据、异常分发），任一处不配套就崩，这是"机制正确性"与"策略正确性"的区别 |
| `tp`/TLB 的 `sfence.vma` | TLB 一致性与页表修改的可见性 | 原理说"改页表要刷 TLB"；本实验的 `tlb_invalidate` 就是 `sfence.vma`，且必须在**写 PTE 之后**调用 |
| `default_pmm` 的 first-fit + 块合并 | 连续内存分配（first-fit / best-fit / buddy） | 原理给出算法分类；本实验用"空闲块首记 property、按地址升序插入、释放时与前/后块合并"实现，是 first-fit 的完整工程版本（外部碎片仍然存在，这正是它比不上 buddy 的地方） |
| `page_init` 的"内核镜像 + 描述符数组 + 空闲区"布局 | 内核态与用户态的物理内存布局、保留区 | 原理只给布局示意图；本实验要把 `end` 符号、`PADDR`/`KADDR`、描述符数组大小、页对齐四件事算到字节，才知道"哪一段可以交给分配器" |

### 6.2 OS 原理中重要、但本实验没有覆盖的知识点

1. **多核调度（SMP）与负载均衡**：本实验只有 `__rq` 一个全局运行队列，所有进程在一条 CPU 上排队。
   真实内核是 per-CPU runqueue + `load_balance`，还要处理迁移、亲和性（`sched_setaffinity`）、
   缓存局部性。ucore 的 `struct sched_class` 里只留了 `load_balance` / `get_proc` 的注释占位。
2. **睡眠/唤醒与交互式调度**：`priority.c` 全是 CPU 密集型、几乎不睡眠。真实系统里进程大量时间在
   等 I/O，需要"唤醒即抢占"（`wakeup_preempt`）、`vruntime` 补偿、交互式进程的优先级提升
   （Linux 的 `sched_latency`、`min_granularity`）。Stride 对这类负载会很不公平。
3. **实时调度**：EDF、Rate-Monotonic、`SCHED_FIFO/SCHED_RR/SCHED_DEADLINE`，涉及可调度性分析
   与截止期保证，本实验完全没有涉及。
4. **现代通用调度器（CFS/EEVDF）**：CFS 用红黑树 + `vruntime` + 权重（nice 值映射到权重，
   不是简单的 `BIG_STRIDE/priority`），EEVDF 更进一步用"虚拟截止期"。本实验的斜堆 + 整数 stride
   是它们的极简祖先，但缺少权重归一化与延迟上界保证。
5. **优先级反转与优先级继承/天花板**：有优先级就必然有反转问题（低优先级进程持有锁、高优先级进程等待），
   本实验没有锁竞争场景，也没有 `priority inheritance`。
6. **组调度 / cgroup / 容器配额**：真实系统按"调度实体"而不是"进程"分配 CPU，
   `cpu.shares`/`cpu.max` 就是比例份额思想在层级上的推广。
7. **能耗感知调度（EAS）、调度器 tickless、CPU 频率调节的协同**：与调度决策耦合但现在极为重要，
   本实验的时钟是固定频率 tick。
8. **调度的可观测性与公平性度量**：真实内核有 `sched_debug`、`/proc/schedstat`、
   P99 调度延迟等指标；本实验只用 `runs`/`acc` 这种粗粒度计数。
9. **进程创建/切换的完整路径**（C 汇总时补充）：
   `do_fork()` 先在 `alloc_proc`/`copy_thread` 中准备好子进程的 PCB 与内核栈帧，随后 `copy_mm()` 调用
   `dup_mmap()` 复制 VMA，并对每个可写页调用 `copy_range(..., share=1)`：父页表项清 `PTE_W`、
   子页表项只读映射同一物理页，父子共享页引用计数加一，从而把复制推迟到写时（COW）；
   当任一方第一次写该页时触发 store page fault，`do_pgfault()` 依据 `page_ref` 判断是独占恢复可写
   还是复制新页，随后返回用户态重试指令。调度器选择“下一个运行谁”只是 `schedule()` 里改一下
   `current` 的目标；真正把 CPU 从旧进程交给新进程的是 `switch_to(old, new)`——它保存旧进程的
   `ra/sp/s0~s11`、恢复新进程的同一组寄存器后 `ret`，新进程从自己上次停在的 `switch_to` 返回点
   （或首次创建时的 `forkret`）继续执行。因此“调度决策”（策略）与“上下文切换”（机制）是两件事：
   前者决定 `next`，后者只负责按 `struct context` 的布局换栈换寄存器，二者通过 `proc_run(next)` 衔接。

### 6.3 AI 协作经验

#### 6.3.1 A 段（2413541 赖鸿毅）

**AI 协作开发的经验：**

1. **按 commit 切分提示词，而不是按文件切分**。一次让 AI 写"整个 `proc.c`"会得到一大坨无法定位的代码；把它拆成"进程核心 / fork / 生命周期 / lab6 字段"四次，每次都能单独编译验证，出错时错误范围只有几十行。
2. **把"插入位置"写进提示词**。本实验最容易翻车的不是算法，而是"把回填代码粘到哪个位置"——粘错就产生一串 `implicit declaration`。提示词里明确"哪个函数放标记处、其余按依赖顺序放末尾"，比事后看警告再返工便宜得多。
3. **让 AI 给验证命令，而不是只说"应该能编译"**。真正有用的是 `make obj/kern/process/proc.o` 这种"单文件、可判定"的命令；同时要问清"符号看不到是不是被内联了"，否则会把 `-O2` 内联误判成代码没写进去。
4. **对 AI 生成的"看起来对"的代码要有检查清单**：注释是否保留、`YOUR CODE` 是否替换、是否多加了不该有的调用（例如在 `alloc_proc` 里入队）、是否碰了框架已有函数。这份清单现在就是每个 commit 的验收步骤。

#### 6.3.2 B 段（2412386 唐港）

1. **提示词里最值钱的不是"写什么"，而是"不许写什么"。** 模块三这次一次通过，靠的是三条禁令：
   不许条件编译（`USE_SKEW_HEAP` 不存在）、不许在 `enqueue` 里记 stride、不许在 `tick` 里调
   `schedule()`。生成式模型很容易"顺手"写出教科书风格的条件编译骨架或对称实现，把语义写错的
   风险藏在"看起来更专业"的代码里。
2. **把单测读成规格。** `tools/test_lab6.c` 里那几行 `assert` 就是最硬的需求文档：`init` 之后
   `max_time_slice == MAX_TIME_SLICE`、`pick_next` 之后 `stride > 0`、清空后 `proc_num == 0`。
   把这些断言原文抄进 `[SPECIFICATION]` 的 Case，比在提示词里写"请保证正确"有效一个数量级。
3. **验证要分层，别一上来就整树 `make`。** 三个人的文件互相依赖，整树编译在 G1 之前根本不会通；
   用 `make obj/…/xxx.o` 做单文件级验证，每个 commit 都能独立判定成败。
4. **回填要"对照 + 定位"，不要"凭记忆重写"。** 用 `git show lab5:code/…` 拿到自己此前的实现做基准，
   再按 lab6 的标记插入；位置规则（manager 放末尾、`page_init` 放标记处）比内容更容易出错。
5. **诚实记录比漂亮记录有用。** 这次没有代码返工，但有两个真实的工程摩擦（构建判定、行号漂移）和
   五个"被提示词提前挡掉"的坑。把"没踩到的坑"按"不约束会怎样"写出来，比编一段"AI 写错了三次"更
   能说明提示词设计的作用。

#### 6.3.3 C 段（2412440 王朝阳）

1. **先读评测脚本，再写代码。** `tools/test_lab6.c` 和 `tools/grade.sh` 就是最精确的需求文档：
   `RR_init` 必须设 `max_time_slice`、类名必须精确匹配、`priority` 输出必须包含哪些行、不能出现
   `user panic at .*`。把这些断言逐条对照实现，比"照着指导书大概写"可靠得多。
2. **中断现场恢复要按"依赖顺序"想清楚。** `RESTORE_ALL` 里 `sp` 是读取 trapframe 的基址，
   必须最后恢复；`sscratch` 在返回用户态前必须写回内核栈顶。这类汇编错误编译器不会提醒，
   只能靠"每一步之后 CPU 处于什么状态"手工推演，再用 `make grade` 的双态返回测试兜底。
3. **中断只记账，切换延迟到统一出口。** 时钟中断只调用 `clock_set_next_event/ticks++/sched_class_proc_tick`，
   不在中断里直接 `schedule()`；这样内核态被时钟打断时不会在中断栈上强行切换。
4. **框架接口要"无状态假设"。** 调度类不能依赖 `current`/`proc_list`/`idleproc`，因为单测在
   `proc_init()` 之前就调用它们；写 `sched.c`/`default_sched.c` 时所有状态都只从 `rq`/`proc` 参数取。
5. **验证要两条腿走路。** `make grade` 验证评分正则和单测，手工 QEMU 验证启动日志和 `priority`
   的 acc 分布；两者互补，避免"只会考试不会启动"。

---

## 附录：小组分工与提交文件清单

| 成员 | 学号 | 负责文件 | 对应章节 |
|---|---|---|---|
| A 赖鸿毅 | 2413541 | `kern/process/proc.c` | 4.1、4.7、6.3.1 |
| B 唐港 | 2412386 | `kern/mm/default_pmm.c`、`kern/mm/pmm.c`、`kern/mm/vmm.c`、`kern/mm/vmm.h`、`kern/schedule/default_sched_stride.c` | 4.4、4.6、4.8、6.1、6.2、6.3.2 |
| C 王朝阳 | 2412440 | `kern/process/switch.S`、`kern/trap/trapentry.S`、`kern/trap/trap.c`、`kern/syscall/syscall.c`、`kern/schedule/sched.c`、`kern/schedule/default_sched.c`、`kern/schedule/fs_sched.c`（Challenge1） | 4.2、4.3、4.5、五、6.3.3 |

### 实机截图清单

| 编号 | 文件 | 内容 |
|---|---|---|
| 图 5-1 | `report/screenshots/screenshot-1-make-grade-60.png` | `make grade`：RR / Stride 单测 OK、check output OK、`Total Score: 60/60` |
| 图 5-2 | `report/screenshots/screenshot-2-stride-priority.png` | `build-priority` + 手工 QEMU：`sched class: stride_scheduler`、`priority` 调度结果、`init check memory pass.` |
