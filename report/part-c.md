# Lab 6 报告草稿 —— C 部分（2412440 王朝阳）

> 本文件是 `report/report.md` 中由 C 撰写的章节草稿，标题层级与 A/B 草稿一致，按序拼接即可。
> C 负责的文件：`kern/trap/trapentry.S`、`kern/trap/trap.c`、`kern/syscall/syscall.c`、
> `kern/process/switch.S`、`kern/schedule/sched.c`、`kern/schedule/default_sched.c`、
> `kern/schedule/fs_sched.c`（Challenge1）、`report/part-c.md`。
> 本文件第五节的实测输出同时可用于回填 A/B 草稿中 `【待 C 补：…】`、`【待 G2 补：…】` 的占位。

---

## 二、实验环境（C 对应的行）

| 成员 | AI 编程工具 | 底层模型 | 备注 |
|------|------------|---------|------|
| 2412440-王朝阳 | TraeCode（终端 Agent） | TraeCode 内置模型 | 负责陷入/返回、系统调用、上下文切换、调度框架、RR 与 Challenge1（FIFO/SJF）；每次改动后用 `make grade` 与手工 QEMU 启动双重验证 |

工具链实测（WSL2 Ubuntu 22.04）：

- `riscv64-unknown-elf-gcc`（`/usr/bin`，带 `riscv64-unknown-elf-gdb → gdb-multiarch` 兼容包装）；
- `qemu-system-riscv64`（`/usr/local/bin` 包装脚本，把 `-device loader,file=X,addr=0x80200000` 转换为 `-kernel X`）；
- 评测命令：`make grade QEMU=qemu-system-riscv64 GDB=gdb-multiarch`；
- 手工运行：`timeout 12 qemu-system-riscv64 -machine virt -nographic -bios default -device loader,file=bin/ucore.img,addr=0x80200000`。

---

## 四、实验内容与实现

### 模块一：陷入与返回、系统调用、上下文切换（lab3/lab4/lab5 回填）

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

### 模块二：Round-Robin 调度类（模块二）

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

### 模块三（挑战）：FIFO / SJF 调度类（Challenge1）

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

实机截图保存在桌面：`lab6-截图1-make-grade-60.png`；完整日志见 `lab6-grade.log`。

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

实机截图保存在桌面：`lab6-截图2-stride-priority.png`；运行日志见 `lab6-priority.log` 等。

### 5.4 挑战任务编译验证

`kern/schedule/fs_sched.c` 随工程一起编译生成 `obj/kern/schedule/fs_sched.o`，无 error / warning；
默认 `sched_init()` 仍绑定 `stride_sched_class`，因此不影响上述 60/60 评分。需要对比时改一行绑定即可。

---

## 六、实验总结与收获（C 段：AI 协作经验，交汇总）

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

## C 部分自检

- [x] `sched.c` 保留 `#include <default_sched.h>`，`sched_init` 名与签名未改
- [x] `default_sched_class.name == "RR_scheduler"`、`stride_sched_class.name == "stride_scheduler"`
- [x] RR/Stride 的 `init` 均设置 `max_time_slice = MAX_TIME_SLICE`
- [x] `proc_tick` 减到 0 置 `need_resched = 1`；Stride 在 `pick_next` 中累加 stride
- [x] 调度类接口不访问 `current` / `proc_list` / `idleproc`
- [x] `trapentry.S` / `trap.c` / `syscall.c` / `switch.S` 编译通过，双态返回与系统调用路径正常
- [x] `make grade` 60/60；手工 QEMU 出现 `sched class: stride_scheduler`、`init check memory pass.`
- [x] 挑战任务 `fs_sched.c` 编译通过，默认不启用，不影响评分
- [x] 提交目录已整理到桌面 `lab6-C-submit-2412440`（7 个源码文件 + 本报告）
