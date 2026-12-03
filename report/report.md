# 操作系统实验报告

## 实验基本信息

| 项目 | 内容 |
|------|------|
| **实验名称** | Lab 5: 用户程序 |
| **小组成员** | 2413541-赖鸿毅、2412386-唐港、2412440-王朝阳 |
| **完成日期** | 2026-12-03 |

### 小组分工

**练习如何分工？**

| 成员 | 负责的练习/模块 |
|------|----------------|
| 2413541-赖鸿毅 | 功能模块二（创建加载第一个用户进程）、功能模块四（退出/让出/终止）、lab3/lab4 中进程相关的回填 |
| 2412386-唐港 | 功能模块三（复制用户进程）、lab2/lab4 内存管理回填、Challenge（COW） |
| 2412440-王朝阳 | 功能模块一（用户态系统调用）、lab3 异常入口与返回、分支任务（gdb 调试） |

**实验报告如何分工？**

- 2413541-赖鸿毅：实验目的、整体逻辑分析、功能模块二/四、AI 协作经验、统稿
- 2412386-唐港：功能模块三、Challenge（COW）
- 2412440-王朝阳：功能模块一、分支任务、测试截图、知识点与 OS 原理对照

---

## 一、实验目的

本实验的主要目的是：

1. 理解「用户态如何获得内核服务」：用户程序通过 `ecall` 触发异常进入内核，内核从 trapframe 取系统调用号和参数完成分发，再由异常返回路径把结果带回用户态。
2. 掌握「第一个用户进程如何被启动」：从内核线程过渡到用户进程，包括 ELF 装载、建立用户地址空间与用户栈、构造 trapframe、通过 `sret` 第一次进入用户态。
3. 掌握「用户进程如何被复制」与「进程如何退出」：`fork` 的地址空间复制、`exit`/`wait` 的僵尸回收与父子进程关系维护，形成进程生命周期的闭环。
4. 学习用 AI 辅助开发操作系统核心代码：设计提示词、验证生成结果、定位编译/运行错误，并总结可复用的经验。

---

## 二、实验环境

### 2.1 构建与运行环境

| 项目 | 内容 |
|------|------|
| 运行环境 | WSL2 Ubuntu 22.04（Windows 11） |
| 交叉工具链 | `riscv64-unknown-elf-gcc 10.2.0` |
| 模拟器 | `qemu-system-riscv64 6.2` |
| 调试器 | `gdb-multiarch 12.1` |
| 构建方式 | `make -j8`；评分 `make grade QEMU=qemu-system-riscv64 GDB=gdb-multiarch` |

### 2.2 AI 编程工具

| 成员 | AI 编程工具 | 底层模型 | 备注 |
|------|------------|---------|------|
| 2413541-赖鸿毅 | DeepSeek Harness（终端 Agent） | deepseek-flash | 用于内核代码生成、编译错误定位与调试推理 |
| 2412386-唐港 | DeepSeek Harness（终端 Agent） | deepseek-flash | 用于内核代码生成、单元测试构造与结果审查 |
| 2412440-王朝阳 | Trae（AI IDE） | deepseek-flash | 用于内核代码生成、编译错误定位、gdb 调试脚本编写与内存泄漏排查 |

**说明：**
- **AI 编程工具**：指具体使用的终端工具、编辑器插件、桌面应用或浏览器界面
- **底层模型**：指该工具使用的大语言模型及版本

---

## 三、实验整体逻辑分析

### 2.1 本章节的逻辑主线

本章围绕「用户程序怎样在操作系统上跑起来」展开，可以拆成四条主线：

1. **用户态如何获得内核服务**：用户程序不能直接访问硬件和内核数据，只能把系统调用号和参数放进约定的寄存器（`a0` 存调用号，`a1~a5` 存参数），用 `ecall` 触发异常进入内核；内核在异常入口保存现场，`syscall()` 从当前进程的 `trapframe` 里取参数分发，最后把返回值写回 `a0`。
2. **第一个用户进程如何被启动**：内核启动时只有内核线程，要进入用户态必须借助异常返回路径。`init_main` 创建 `user_main` 内核线程，`user_main` 通过 `kernel_execve` 把镜像里的用户程序 ELF 装进当前进程，并把执行流送进 `__trapret`，由 `sret` 第一次回到用户态。
3. **用户进程如何被复制**：`fork` 需要复制进程控制块、内核栈、`trapframe` 和用户地址空间（vma 与页映射），子进程从 `fork` 返回 0，父子进程各自独立运行。
4. **进程如何退出**：`exit` 只负责把退出意图送进内核，真正的回收分两步——进程自己释放用户地址空间并变成僵尸，父进程在 `wait` 里回收内核栈和 `proc_struct`。

把四条主线串起来，就是一条完整链路：**用户程序 → `ecall` → 异常入口 → 系统调用分发 → 进程管理/虚拟内存管理 → 调度 → 异常返回（`sret`）→ 用户程序继续执行**。其中 `trapframe` 是贯穿全链路的核心数据结构：进入内核时保存用户现场，返回用户态时恢复现场，`fork` 时被复制，`exec` 时被重写，`exit` 后被丢弃。

### 2.2 功能的逐步实现

按依赖关系，本实验的功能是这样逐步搭起来的：

1. **先做异常入口与返回（`trapentry.S` 的 `RESTORE_ALL` + `trap.c`）**。这是所有功能的前提：lab3 的 `RESTORE_ALL` 只适用于纯内核系统（恢复 `sp` 用 `addi sp, sp, 36*REGBYTES`），而用户进程有两个栈，必须根据 `sstatus.SPP` 判断来向、把内核栈顶写回 `sscratch`、并从 trapframe 恢复用户 `sp`。没有这条双向返回路径，后面任何用户态功能都无从运行。
2. **再做系统调用分发（`syscall.c`）**。它是用户态请求进入内核后的第一站：校验调用号、取参数、调用进程管理层的 `do_*`，并把结果写回 `tf->gpr.a0`。
3. **补齐用户进程需要的地址空间基础（lab2/lab4 回填）**。用户进程需要自己的页表和物理页，所以要先有 `page_init`、`page_insert/page_remove`、`copy_range`、`dup_mmap` 等。
4. **实现第一个用户进程的启动链（`alloc_proc` → `kernel_thread` → `proc_init` → `load_icode` → `kernel_execve`）**。有了地址空间基础，才能把 ELF 装进新地址空间并构造用户态入口上下文。
5. **实现进程复制（`do_fork`）**。有了第一个用户进程，才谈得上复制它；`fork` 依赖前一步的地址空间复制能力。
6. **最后补齐生命周期收尾（`do_exit` / `do_wait` / `do_kill` / `do_yield`）**。进程能创建、能复制之后，必须有退出与回收机制，否则僵尸进程无人回收、父进程永远睡眠，整个链路的逻辑无法闭合。

这个顺序不是随意安排的：**返回路径 → 服务入口 → 内存基础 → 启动链 → 复制 → 收尾**，每一步都建立在前一步之上，也正好对应四条主线的依赖关系。

---

## 四、实验内容与实现

### 功能模块：用户态系统调用

**负责人：** 2412440-王朝阳

本模块负责打通「用户态主动陷入内核」这条路径：`kern/trap/trapentry.S` 提供异常入口与返回的汇编骨架，`kern/trap/trap.c` 完成中断/异常的分发，`kern/syscall/syscall.c` 实现 9 个系统调用与统一分发。

#### 模块功能描述

1. **入口**：用户态执行 `ecall` 后，硬件按 `stvec` 跳到 `__alltraps`；`SAVE_ALL` 把 31 个通用寄存器、`sscratch`、`sstatus`、`sepc` 等压成 36 槽 × 8 字节 = 288 字节的 `trapframe`，随后 `move a0, sp; jal trap`，把 `tf` 指针作为 `trap()` 的第一个参数。
2. **分发**：`trap()` 读 `tf->cause`：最高位为 1 表示中断，交给 `interrupt_handler`；否则是异常，交给 `exception_handler`。
3. **系统调用**：`exception_handler` 遇到 `CAUSE_USER_ECALL` 时先执行 `tf->epc += 4`（跳过 `ecall` 指令本身，否则 `sret` 会原地重入），再调用 `syscall()`；`syscall()` 从 `tf->gpr.a0` 取调用号、从 `a1~a5` 取参数，结果写回 `tf->gpr.a0`。
4. **返回**：`__trapret` 执行 `RESTORE_ALL`。关键在双态判断：`sstatus.SPP == 0`（返回用户态）时先把内核栈顶写回 `sscratch`，再从 trapframe 恢复用户 `sp`，最后 `sret`；`SPP == 1`（返回内核态）时不碰 `sscratch`，直接恢复现场。

#### 需要实现/修改的函数

```c
// kern/trap/trap.c
void interrupt_handler(struct trapframe *tf);   // 时钟中断：clock_set_next_event、ticks++、按 TICK_NUM 置 need_resched
void exception_handler(struct trapframe *tf);   // 用户 ecall → syscall；其它异常按用户/内核分别处理

// kern/syscall/syscall.c
static int sys_exit(int error_code);
static int sys_fork(void);
static int sys_wait(int pid, int *store);
static int sys_exec(const char *name, int argc, const char **argv);
static int sys_yield(void);
static int sys_kill(int pid);
static int sys_getpid(void);
static int sys_putc(int c);
static int sys_pgdir(void);
void syscall(void);
```

调用链：`user ecall → __alltraps → trap → exception_handler → syscall → sys_xxx → do_xxx → __trapret → sret`。

#### 最终提示词

```text
在 ucore lab5（RISC-V 64）框架中完成功能模块一（系统调用），只修改三个文件：
1) kern/trap/trapentry.S：实现双态 RESTORE_ALL（SPP==0 时把内核栈顶写回 sscratch，
   最后从 trapframe 恢复 sp），并在 __alltraps 中 SAVE_ALL 后补 move a0, sp; jal trap。
2) kern/trap/trap.c：实现 interrupt_handler（IRQ_S_TIMER 只做 clock_set_next_event、
   ticks++、每 TICK_NUM 置 need_resched）和 exception_handler（CAUSE_USER_ECALL 时
   epc += 4 并调 syscall；用户态其它异常打印 trapframe 后置 PF_EXITING；内核态异常
   panic），exception_handler 不能是 static。
3) kern/syscall/syscall.c：在 syscalls 表上方补 9 条 static 声明，实现 sys_exit/fork/
   wait/exec/yield/kill/getpid/putc/pgdir 与 syscall 分发（a0 调用号、a1..a5 参数、
   结果写回 a0，非法号返回 -E_INVAL，sys_fork 传 current->tf->gpr.sp，sys_wait/sys_exec
   先 user_mem_check，sys_pgdir 直接返回 0）。
要求：保留 //lab5 注释，把 YOUR CODE 换成学号 2412440；三个文件分别通过
make obj/kern/trap/trapentry.o、obj/kern/trap/trap.o、obj/kern/syscall/syscall.o，
集成后 make grade 达到 130/130。
```

#### 实现迭代过程

第一轮先保证「能编译」：把三个文件分别单独编译作为门禁（`make obj/kern/trap/trapentry.o`、`obj/kern/trap/trap.o`、`obj/kern/syscall/syscall.o`），挡住声明与类型错误。此时 `exception_handler` 被写成 `static`，编译可以通过，但链接 `tools/test_lab5.c` 时找不到符号，改为外部链接。

第二轮跑通「进入内核」：最初漏掉 `tf->epc += 4`，`sret` 回到同一条 `ecall` 形成死循环；补上后 `exit` 能正常结束。

第三轮修返回路径：`RESTORE_ALL` 最初无条件把 `sp` 写回 `sscratch`，当内核态被时钟中断嵌套时会把内核栈顶覆盖成用户栈。改为按 `sstatus.SPP` 双态处理：返回用户态才写 `sscratch` 并从 trapframe 恢复 `sp`。

第四轮对齐 `do_fork` 语义：`sys_fork` 必须把 `current->tf->gpr.sp` 作为 `stack` 传给 `do_fork(0, stack, current->tf)`，否则子进程返回用户态时栈指针错误；`do_fork` 内部会拷贝 `current->tf` 并改写 `a0 = 0`。

第五轮补边界：`sys_wait`、`sys_exec` 先用 `user_mem_check` 校验用户指针，非法地址返回 `-E_INVAL`；`syscall()` 对越界调用号同样返回 `-E_INVAL`，并把结果统一写回 `tf->gpr.a0`。

#### 踩坑记录

- 时钟中断里不要调用 `print_ticks`，否则刷屏会掩盖真正的用户程序输出；只做 `clock_set_next_event`、`ticks++`、置 `need_resched`。
- `exception_handler` 里用户态非 `ecall` 异常应把进程置为 `PF_EXITING` 并让其退出，内核态异常则直接 `panic`，两者不能混为一谈。
- `sys_pgdir` 只用于打印页表，直接返回 0 即可；不要在里面做地址翻译，否则会破坏返回值约定。

---

### 功能模块：创建加载第一个用户进程

**负责人：** 2413541-赖鸿毅

#### 模块功能描述

**需要实现/修改的函数：**

```c
static struct proc_struct *alloc_proc(void);
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf);
void proc_init(void);
static int init_main(void *arg);
static int user_main(void *arg);
static int kernel_execve(const char *name, unsigned char *binary, size_t size);
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
static int load_icode(unsigned char *binary, size_t size);
int do_wait(int pid, int *code_store);
```

**功能说明：**

本模块负责把系统从「只有内核线程在运行」推进到「第一个用户程序在用户态真正开始执行」，是连接内核态与用户态的桥梁。

- `alloc_proc` 分配并初始化进程控制块。除了 `state`、`pid` 等基本字段，lab5 还需要把 `mm`、`tf`、`wait_state`、`exit_code`、`cptr/yptr/optr` 一并清零，并把 `pgdir` 设为内核页表的**物理地址**（`boot_pgdir_pa`），因为 `proc_run` 要直接用它写 `satp`。
- `kernel_thread` 是「造一个内核线程」的入口。它构造一个临时 trapframe，把函数指针放进 `s0`、参数放进 `s1`、`epc` 设为 `kernel_thread_entry`，再调用 `do_fork`。之所以要用 trapframe 而不是 `context`，是因为新进程第一次被调度时走的是 `forkret → __trapret → RESTORE_ALL`，`s0/s1` 最终是从 trapframe 里恢复的，放在 `context` 里会被覆盖。
- `copy_thread` 把 trapframe 复制到新进程内核栈顶，把 `gpr.a0` 置 0（子进程 `fork` 返回 0），根据 `esp` 是否为 0 决定子进程的用户栈指针（内核线程用栈顶 trapframe），并把 `context.ra` 设为 `forkret`、`context.sp` 设为 trapframe，这样 `switch_to` 第一次切到它时就从 `forkret` 开始。
- `proc_init` 建立 0 号进程 `idleproc`（沿用 boot stack、`need_resched = 1`、不进 `proc_list`），再由它创建 1 号进程 `initproc`（跑 `init_main`）。
- `init_main` 创建 `user_main` 内核线程，然后循环 `do_wait` 回收所有用户进程；全部退出后打印 `all user-mode processes have quit.` 和 `init check memory pass.`，并断言内存没有泄漏。
- `user_main` 负责「选程序」：编译时通过 `-DTEST=xxx` 指定用户程序，用 `KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE)` 选镜像里的二进制；不加 `TEST` 时默认执行 `exit`。
- `load_icode` 完成真正的装载：校验 ELF 头、创建 `mm` 与页表、按 `PT_LOAD` 段建立 vma 并逐页分配物理页（先把整页清零，再把文件内容拷进去，`filesz` 之后自然是 bss）、建立用户栈 vma 并分配 256 页、切换 `satp`、最后把 `current->tf` 配成用户程序入口（`sp = USTACKTOP`、`epc = e_entry`、清 `SSTATUS_SPP`、置 `SSTATUS_SPIE`）。
- `do_execve` 负责「换程序」：先把用户态的 `name` 拷到内核缓冲（切完页表就回不到旧地址空间了），再释放旧 `mm`，然后调用 `load_icode`，最后更新进程名。
- `kernel_execve` 是「从内核线程切进用户态」的关键一步。它不能只调用 `do_execve`——那样只完成了内存与进程映像的准备，执行流仍停在 S 态。正确做法是把 `sp` 指向 `load_icode` 配好的 trapframe，然后跳到 `__trapret`，复用异常返回路径，由 `sret` 进入用户态。
- `do_wait` 负责回收：按 `pid` 精确等待或等待任意子进程；有僵尸就回收（`unhash_proc`、`remove_links`、`put_kstack`、`kfree`），没有就置 `WT_CHILD` 睡眠；`pid < 0` 或没有子进程时返回 `-E_BAD_PROC`。

本模块与其它模块的交互：向上被 `sys_fork`/`sys_exec` 调用，向下依赖 `kern/mm` 的 `mm_create`、`setup_pgdir`、`mm_map`、`pgdir_alloc_page`，并与功能模块三的 `do_fork` 共用「创建进程」的框架。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词：

````markdown
你是 riscv64 ucore(lab5) 内核开发助手。请在 kern/process/proc.c 的 "lab5 function2" 注释位内实现
alloc_proc / kernel_thread / copy_thread / proc_init / init_main / user_main / kernel_execve / do_execve / load_icode，
并保持函数签名不变。

【可用接口】
- 进程：alloc_proc、setup_kstack、copy_thread、do_fork、get_pid、hash_proc、set_links、wakeup_proc、find_proc、schedule
- 内存：mm_create、setup_pgdir、mm_map、dup_mmap、exit_mmap、mm_destroy、pgdir_alloc_page、page2kva、PADDR
- 结构：struct proc_struct、struct mm_struct、struct trapframe、struct elfhdr、struct proghdr

【硬约束】
1. RV64、S 态；页表基址写 satp 时必须是物理地址：mm->pgdir 是内核虚拟地址，要用 PADDR(mm->pgdir)。
2. kernel_thread 必须构造局部 trapframe（s0=fn、s1=arg、epc=kernel_thread_entry、status 置 SPP/SPIE），
   再 do_fork(clone_flags | CLONE_VM, 0, &tf)；不要用 context.s0/s1 传参，它会被 RESTORE_ALL 覆盖。
3. copy_thread 必须把 trapframe 放在 proc->kstack + KSTACKSIZE 处，置 gpr.a0 = 0，
   并按 esp==0 区分内核线程与用户 fork 的栈指针。
4. load_icode 必须清 SSTATUS_SPP、置 SSTATUS_SPIE，切页表后 flush_tlb()。
5. kernel_execve 必须 mv sp, current->tf 后跳 __trapret，不能只 return do_execve(...)。
6. user_main 必须支持 #ifdef TEST 分支：KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE)，否则 KERNEL_EXECVE(exit)。

【验收】
- 编译：make obj/kern/process/proc.o 通过；
- 运行：make qemu 打印出 all user-mode processes have quit. 与 init check memory pass.，
  且 make grade 中 [Test Process Create] PASS。

【输出格式】
只输出该注释位内可直接粘贴的 C 代码，不重排文件、不加省略号、不修改头文件。
````

#### 实现迭代过程

本模块的实现经历了 3 次迭代，过程如下：

##### 第一次迭代

**遇到的问题：**

- 问题 1：`kernel_thread` 最初写成「`do_fork(CLONE_VM, 0, NULL)` 之后再设置子进程 `context.s0/s1`」，编译能过，但内核线程一被调度就跳到错误地址。
  原因分析：新进程第一次运行走的是 `forkret → __trapret → RESTORE_ALL`，`RESTORE_ALL` 会从 **trapframe** 恢复 `s0/s1`，`context` 里的值在这条路径上根本不会被用到。

**问题解决策略：**

- 针对问题 1：改为在 `kernel_thread` 里构造局部 `struct trapframe tf`（`s0 = fn`、`s1 = arg`、`epc = kernel_thread_entry`、`status` 置 SPP 和 SPIE），一路传到 `do_fork`，由 `copy_thread` 复制到新进程内核栈顶。

**最终结果：**

- ✅ 编译通过
- ✅ M1 阶段 `initproc` 能正常打印并退出

##### 第二次迭代

**遇到的问题：**

- 问题 1：`load_icode` 里把 `mm->pgdir` 直接写进 `satp`，`make qemu` 一进用户态就跑飞，且没有任何编译错误。
  原因分析：`setup_pgdir` 用 `page2kva()` 给 `mm->pgdir` 赋值，它是**内核虚拟地址**；而 `lsatp()` 的实现只是把参数右移 12 位后写进 `satp`，需要的是**物理地址**。虚拟地址的高位会被当成 PPN，页表基址直接错掉。

**问题解决策略：**

- 针对问题 1：`current->pgdir = PADDR(mm->pgdir)`，切页表统一用物理地址；`do_exit` 里切回内核页表也改用 `boot_pgdir_pa` 而不是 `boot_pgdir_va`；并在切页表后补 `flush_tlb()`。

**最终结果：**

- ✅ 编译通过
- ✅ 代码复核后 `satp` 相关路径全部改成物理地址

##### 第三次迭代

**遇到的问题：**

- 问题 1：`copy_thread` 忘记把 `gpr.a0` 置 0，导致子进程从 `fork` 返回父进程的 pid，`exit.c` 里 `if ((pid = fork()) == 0)` 永远不成立，子进程分支不执行。
- 问题 2：`user_main` 最初只写了 `KERNEL_EXECVE(exit)`，没有 `#ifdef TEST` 分支，`make grade` 的 13 个用例全部跑成 `exit`。
- 问题 3：`do_execve` 一开始在 `load_icode` 之后才读 `name`，而 `name` 可能是用户态指针，此时旧地址空间已经释放。

**问题解决策略：**

- 针对问题 1：`copy_thread` 中显式 `proc->tf->gpr.a0 = 0`。
- 针对问题 2：`user_main` 增加 `#ifdef TEST → KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE)`，`#else` 分支才用 `KERNEL_EXECVE(exit)`。
- 针对问题 3：`do_execve` 进入时先把 `name` 经 `copy_from_user` 拷进内核缓冲 `kname`，再释放旧 `mm`、调用 `load_icode`，最后 `set_proc_name(current, kname)`。

**最终结果：**

经过 3 次迭代，该模块最终：
- ✅ 编译通过
- ✅ 相关测试通过
- ✅ 功能符合预期

**关键改进点总结：**

1. 在提示词中明确了「`kernel_thread` 必须用局部 trapframe 传 `s0/s1`」，避免再走 `context` 的弯路。
2. 在提示词中补充了「`satp` 需要物理地址，`mm->pgdir` 需要 `PADDR`」这条约束，这是最容易漏、且编译阶段完全看不出来的错误。
3. 在提示词中把 `user_main` 的 `#ifdef TEST` 分支写成硬性验收条件，避免评分时全部跑错程序。

---

### 功能模块：复制用户进程

**负责人：** 2412386-唐港

#### 模块功能描述

**需要实现/修改的函数：**

```c
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
```

**功能说明：**

本模块负责把父进程的执行环境复制成一个可以独立运行的新进程，是 `fork` 在内核侧的落地实现。四条函数从「总流程」到「页粒度」逐层收敛：

- `do_fork` 是总入口，本身一行汇编都不写，只按顺序把四样东西拼起来：进程控制块（`alloc_proc`）、内核栈（`setup_kstack`）、地址空间（`copy_mm`）、首次切换上下文（`copy_thread`），最后在关中断的临界区里完成 `get_pid` / `hash_proc` / `set_links`，再 `wakeup_proc` 让子进程可运行。子进程的 `tf->gpr.a0` 由 `copy_thread` 置 0，所以 `fork` 在子进程里返回 0；父进程拿到的是子进程 pid。
- `copy_mm` 决定「子进程用哪份地址空间」，有三条路径：父进程是内核线程（`current->mm == NULL`）时直接返回，子进程沿用 `boot_pgdir_pa`；带 `CLONE_VM` 时共享父进程的 `mm` 并把引用计数加 1；普通 fork 则 `mm_create` → `setup_pgdir` → `dup_mmap` 造一份独立的。无论哪条路径，只要成功，`proc->pgdir` 都必须是**物理地址**（`PADDR(mm->pgdir)`），因为 `proc_run` 要拿它直接写 `satp`。
- `dup_mmap` 只做「记账 + 派活」：按 vma 粒度把父进程的每个虚拟区间用 `mm_map` 登记到子进程，再对每个区间调用一次 `copy_range`。它自己一次页表都不写，操作的是 `kmalloc` 出来的 `mm_struct` / `vma_struct`。
- `copy_range` 是唯一真正碰页表和物理内存的地方：逐页取父 PTE、判断该页是否已装入、分配新物理页、`memcpy` 整页内容、再用 `page_insert` 装进子页表。它的 `share` 参数留给 Challenge 的 COW 使用（见下一节）。

本模块与其它模块的交互：向上被 `sys_fork` 间接调用；向下依赖 lab2/lab4 的 `page_insert`、`pgdir_alloc_page`、`get_pte` 与 lab4 的虚拟内存框架（`mm_map`、`insert_vma_struct`）；并与功能模块二的 `kernel_thread` 共用同一个 `do_fork`（内核线程走 `CLONE_VM` + `current->mm == NULL` 这条路径）。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词（完整原文见 `report/prompt.md` 的 P3、P4 两节）：

````markdown
你是 riscv64 ucore(lab5) 内核开发助手。请在 kern/mm/pmm.c、kern/mm/vmm.c、kern/process/proc.c
的 "lab5 function3" 注释位内实现 do_fork / copy_mm / dup_mmap / copy_range，保持函数签名不变。

【可用接口】
- 进程：alloc_proc、setup_kstack、put_kstack、copy_thread、get_pid、hash_proc、set_links、wakeup_proc、find_proc
- 内存：mm_create、setup_pgdir、put_pgdir、dup_mmap、exit_mmap、mm_destroy、mm_map、get_pte、page_insert、
        page_remove_pte、pte2page、page2kva、alloc_page、free_page、tlb_invalidate
- 结构：struct proc_struct、struct mm_struct、struct vma_struct、struct Page、struct trapframe
- 宏：CLONE_VM(0x100)、PGSIZE、PTE_V/R/W/X/U、KSTACKSIZE、PADDR

【硬约束】
1. mm->pgdir 是内核虚拟地址，proc->pgdir 必须是物理地址：PADDR(mm->pgdir)。
2. current->mm == NULL（内核线程）时 copy_mm 必须立即返回 0，不得 mm_create、不得加引用计数，
   否则 proc_run 会把 satp 写成一张没有内核映射的新页表。
3. set_links 内部已完成 list_add(&proc_list,...) 与 nr_process++，do_fork 里不得重复。
4. proc->parent = current 必须在 set_links 之前设置。
5. 引用计数只能在新 mm 完全建好之后递增；失败清理顺序：dup_mmap 失败 →
   exit_mmap → put_pgdir → mm_destroy（exit_mmap/mm_destroy 内部断言 mm_count == 0）。
6. copy_range 里不得再调 page_ref_inc / tlb_invalidate：page_insert 已经做过了。
7. dup_mmap 必须先 mm_map 再 copy_range；失败时只返回错误码，不销毁 to。
8. 本工程没有定义 true/false，布尔字面量一律写 1/0。

【验收】
- 编译：make obj/kern/mm/pmm.o obj/kern/mm/vmm.o obj/kern/process/proc.o 通过；
- 运行：check_alloc_page / check_pgdir / check_boot_pgdir / check_vma_struct 全部 succeeded；
  kernel_execve: pid = 2, name = "exit". 与 exit pass. 能正常打印；make grade 不下降。

【输出格式】
只输出注释位内可直接粘贴的 C 代码，不重排文件、不加省略号、不修改头文件。
````

#### 实现迭代过程

本模块三个文件（`pmm.c`、`vmm.c`、`proc.c`）可以并行推进，但依赖顺序是固定的：`copy_range` → `dup_mmap` → `copy_mm` → `do_fork`。迭代中遇到的真实问题如下。

**1. lab2 的分配器不能整文件拷回 lab5。**
lab5 的 `default_pmm.c` 是「把 lab2 的实现删掉」得到的骨架，两者只差那 139 行实现，所以第一版直接整文件覆盖，编译立刻失败：

```
kern/mm/default_pmm.h:7: note: previous declaration of 'free_area' was here
```

原因是 lab5 的 `default_pmm.h` 比 lab2 多了 `extern free_area_t free_area;`，而 lab2 的 `.c` 里写的是 `static free_area_t free_area;`。去掉 `static` 即通过。最终采用的做法是「只从 `git show lab2:...` 取出实现、填进 lab5 骨架」，`basic_check` / `default_check` 一个字不改。

**2. `page_insert` 的失败路径有一个隐式契约。**
`copy_range` 在 `page_insert` 失败时要 `free_page(npage)`，而 `page_insert` 内部是先 `get_pte` 再 `page_ref_inc`：`get_pte` 失败时提前返回，此时新页的 `ref` 仍为 0，`free_page` 才安全。这条契约编译期看不出来，只能靠读 `page_insert` 的实现确认，因此在代码里用注释把它固定下来。

**3. `copy_mm` 的三条分支顺序错了会静默出错。**
如果先判 `CLONE_VM` 再判 `current->mm == NULL`，内核线程创建时 `current->mm` 为 NULL，`mm_count_inc(NULL)` 直接崩。正确顺序是「先判内核线程、再判 CLONE_VM、最后才是复制」。这个错误在 `proc_init` 跑起来之前很难暴露，因为此前没有任何 fork。

**4. 布尔字面量在本工程不可用。**
`bool share` 作为形参能编译，但 `share = true` 会报 `'true' undeclared`——本工程的 `bool` 只是 `defs.h` 里的整型别名，没有引入 `<stdbool.h>`。因此所有布尔一律写 1/0。

**5. 验证方式：先单元测试，后联调。**
由于 `trap.c` / `syscall.c` 由其他同学负责，`make qemu` 在早期无法跑到用户态。为此在临时副本里给 `vmm_init()` 末尾挂了一个只依赖本模块的单元测试：手工 `mm_create` + 手工 `page2kva(alloc_page())` 造页表、调用 `dup_mmap`，然后断言「子页 PTE 有效、指向新物理页、与父页内容逐字节一致、父子 `page_ref` 均为 1、父页 PTE 未被改动、只登记未装页的 vma 不会被凭空映射」，跑完即 panic 停在测试点。正是这个测试在联调前就确认了 `copy_range` / `dup_mmap` 的行为正确。

**6. 单元测试顺带发现了 `load_icode` 的一个独立 bug。**
把 `cowtest` 编出来后用 `readelf -l` 看段布局，发现纯 `.bss` 的 `PT_LOAD` 是 `FileSiz=0 / MemSiz>0`，而 `load_icode` 里有 `if (ph->p_filesz == 0) continue;`，整个段被跳过，`cowbuf` 从未被映射。同样的问题会让评分项 `testbss`（`bigarray`，`FileSiz=0 / MemSiz=0x400000`）在第一行就缺页被杀。这是 `load_icode` 自身的缺陷、与 COW 无关，已反馈给功能模块二的负责人，由其在该模块的独立修复提交 `754d442`（lab5-2: fix load_icode 纯 bss 段未映射）中处理：只删除了那三行 `continue` 并补充了注释，`mm_map` 仍按 `p_memsz` 登记、`memset` 负责把 bss 清零、内层的 `copy_start < copy_end` 守卫保证不会越界拷贝。


---

### 功能模块：其余系统调用

**负责人：** 2413541-赖鸿毅

#### 模块功能描述

**需要实现/修改的函数：**

```c
int do_exit(int error_code);
int do_yield(void);
int do_kill(int pid);
```

**功能说明：**

本模块是用户程序生命周期的「收尾」部分，三个函数分别对应「结束、让出、终止」。

- `do_exit` 负责进程退出。它先做安全检查（`idleproc` 和 `initproc` 不允许退出），然后回收用户地址空间：**先切回内核页表**（此时 `satp` 还指着即将被释放的用户页表），再用 `mm_count_dec` 判断是否真的可以销毁（为 COW 和共享地址空间留余地），依次 `exit_mmap`、`put_pgdir`、`mm_destroy`。接着把当前进程置为 `PROC_ZOMBIE` 并记录 `exit_code`；在关中断的临界区里唤醒正在等我的父进程，并把自己的子进程全部过继给 `initproc`（避免孤儿进程）；最后 `schedule()` 让出 CPU。进程自己的内核栈和 `proc_struct` 不能在这里释放——代码还在用它们，只能留给父进程在 `do_wait` 里回收。
- `do_yield` 只做一件事：把 `need_resched` 置 1。真正的切换由 `trap()` 在返回用户态前调用 `schedule()` 完成，这样「让出 CPU」与「异常返回」的时机保持一致。
- `do_kill` 向目标进程发退出意图：置 `PF_EXITING`，如果目标正在可中断等待就顺便唤醒它；目标在下次从内核返回用户态前会被 `do_exit` 收掉。非法 `pid` 返回 `-E_INVAL`，已经在退出的进程返回 `-E_KILLED`。

这三个函数与 `do_wait`、`schedule`、`trap()` 紧密配合：`do_exit` 负责「变成僵尸并唤醒父进程」，`do_wait` 负责「回收僵尸」，`do_kill` 负责「让别的进程进入退出路径」，`do_yield` 负责「主动给调度器让路」。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词：

````markdown
你是 riscv64 ucore(lab5) 内核开发助手。请在 kern/process/proc.c 的 "lab5 function4" 注释位内实现
do_exit、do_yield、do_kill，签名保持不变。

【可用接口】
- 内存：exit_mmap、put_pgdir、mm_destroy、mm_count_dec、lsatp、boot_pgdir_pa、flush_tlb
- 进程：schedule、wakeup_proc、unhash_proc、remove_links、put_kstack、find_proc
- 状态位：PF_EXITING、WT_CHILD、WT_INTERRUPTED、PROC_ZOMBIE、PROC_SLEEPING
- 同步：local_intr_save / local_intr_restore

【硬约束】
1. do_exit 不能让 idleproc、initproc 退出；释放用户 mm 前必须先切回内核页表（物理地址 boot_pgdir_pa）。
2. mm 要用 mm_count_dec(mm) == 0 判断是否真的销毁，兼容后续 COW 的共享 mm。
3. 退出时自己的内核栈与 proc_struct 不能释放，交给父进程的 do_wait。
4. 子进程过继给 initproc，并在关中断临界区内完成进程树修改。
5. do_kill(-1) 必须返回 -E_INVAL；do_yield() 返回 0 且让 current->need_resched == 1。

【验收】
- 编译：make obj/kern/process/proc.o；
- 行为：tools/test_lab5.c 的 [Test Process Control] PASS（do_yield()==0、do_kill(-1)==-E_INVAL）。

【输出格式】
只输出注释位内可直接粘贴的代码，不改其它函数。
````

#### 实现迭代过程

本模块的实现经历了 2 次迭代，过程如下：

##### 第一次迭代

**遇到的问题：**

- 问题 1：`do_exit` 一开始直接 `exit_mmap` + `put_pgdir`，运行到用户进程退出时内核崩。
  原因分析：此时 `satp` 还指向这个进程自己的页表，而 `exit_mmap` 会把这张页表释放掉，后续任何访存（包括打印、调度）都在用一张不存在的页表。

**问题解决策略：**

- 针对问题 1：在释放前先 `lsatp(boot_pgdir_pa); flush_tlb();` 切回内核页表，再回收用户地址空间。

**最终结果：**

- ✅ 编译通过
- ✅ 用户进程退出时不再崩

##### 第二次迭代

**遇到的问题：**

- 问题 1：担心 `init_main` 用 `do_wait(0, &code)` 时 `current->mm == NULL` 会让 `user_mem_check` 崩。
  原因分析：内核线程没有用户地址空间，`user_mem_check` 对 `mm == NULL` 的情况会走 `KERN_ACCESS` 分支，判断是否是内核可访问地址。

**问题解决策略：**

- 针对问题 1：确认 `user_mem_check` 的 `KERN_ACCESS` 分支后，`init_main` 传 `&code`（内核栈地址）是安全的；正式实现里 `init_main` 用 `do_wait(0, NULL)`，不需要退出码。

**最终结果：**

经过 2 次迭代，该模块最终：
- ✅ 编译通过
- ✅ 功能符合预期

**关键改进点总结：**

1. 在提示词中把「释放用户 mm 前先切回内核页表」列成硬约束，并明确了物理地址 `boot_pgdir_pa`。
2. 把「`mm` 用引用计数判断」写进约束，为 Challenge 的 COW 留出扩展空间。

---

### 分支任务：gdb 调试系统调用与返回

**负责人：** 2412440-王朝阳

#### 调试环境与启动步骤

本机没有 `riscv64-unknown-elf-gdb`，统一使用 `gdb-multiarch`，因此 Makefile 的 `debug` / `gdb` 目标需要显式传工具名：

```bash
cd /mnt/c/Users/23688/Desktop/lab5-submit/code
make debug QEMU=qemu-system-riscv64 GDB=gdb-multiarch   # 终端 A：QEMU 以 -S -s 停住
make gdb   QEMU=qemu-system-riscv64 GDB=gdb-multiarch    # 终端 B：连接 localhost:1234
```

实际调试时把这两步封装成了一个脚本 `dbg.sh`（Windows 下直接运行 `debug.bat`）：它负责构建内核、后台启动 `qemu-system-riscv64 -S -gdb tcp::1234`、把串口输出重定向到 `qemu.log`，再自动用 `gdb-multiarch` 连接；退出 gdb 时自动关闭 QEMU，避免残留进程占用端口。

#### 用户态符号与断点

内核符号由 `file bin/kernel` 加载；要跟踪用户程序（如 `exit`）还需单独加载用户 ELF：

```gdb
(gdb) add-symbol-file obj/__user_exit.out
(gdb) b main          # 用户程序 main
(gdb) c
```

在用户 `main` 停住后，用 `disas` 找到 `ecall` 指令地址，配合 `b *<addr>` 和 `si`，可以在执行 `ecall` 的前一刻观察 `a0`（系统调用号）与 `a1~a5`（参数）。

#### 观察 ecall → sret 的完整路径

以 `exit` 为例：

1. 用户态执行 `ecall`，`si` 一步后 `pc` 变为 `stvec` 指向的 `__alltraps`，特权级由 U 切到 S；
2. 连续 `si` 走完 `SAVE_ALL`，`p/x $sp` 指向刚压好的 trapframe，`p/x $a0` 等于该地址；再 `si` 进入 `trap()`；
3. `bt` 可见调用栈 `trap → exception_handler → syscall → sys_exit → do_exit`；此时 `p tf->gpr.a0` 为调用号，`p tf->epc` 指向 `ecall`，`p tf->cause` 为 8（`CAUSE_USER_ECALL`）；
4. `do_exit` 之后进程不再返回，`sret` 路径改用 `getpid` / `yield` 这类有返回值的系统调用观察：在 `b __trapret` 处命中后 `p/x $pc`、`p/x $sp`，再 `si` 可看到 `sret` 把 `pc` 恢复为 `sepc`、特权级回到 U。

#### QEMU 侧的关键流程与 TCG 翻译

- `ecall` 在 `target/riscv/insn_trans/trans_rvi.c.inc` 中被翻译为对异常 helper 的调用（`gen_helper_raise_exception`）；`sret` 在 `target/riscv/insn_trans/trans_system.c.inc` 中翻译为 `gen_helper_sret`。
- helper 最终进入 `target/riscv/op_helper.c` 与 `target/riscv/cpu_helper.c` 的 `riscv_cpu_do_interrupt`：读取 `stvec`、写 `sepc/scause/stval`、更新 `sstatus`（SPP/SPIE）、切换特权级并跳转到 `stvec`。
- TCG 语义：`ecall` 不是普通过程调用，而是一条会结束当前 translation block 的指令。helper 执行后 CPU 从新的 `pc`（`stvec`）重新取指、重新翻译，因此 gdb 单步时表现为「一条 `ecall` 之后直接停在 `__alltraps`」，中间没有常规调用栈帧。

#### 踩坑记录

1. 直接 `make gdb` 会调用不存在的 `riscv64-unknown-elf-gdb`，必须加 `GDB=gdb-multiarch`；
2. `-S` 让 QEMU 停在固件（OpenSBI，`pc = 0x1000`）而不是内核入口，需先 `b kern_init` 再 `c`；
3. 忘记 `add-symbol-file` 时，用户态地址全部显示为 `??`，`b main` 也不会命中；
4. `exit` 的 `do_exit` 不返回，想观察 `sret` 必须换一个有返回值的系统调用；
5. 串口输出被重定向到 `qemu.log`，gdb 终端里看不到 `cprintf` 属正常，另开终端 `tail -f qemu.log` 即可。

#### 调试截图

> 截图待补，统一放在 `report/images/`：

- `report/images/gdb-ecall.png`：用户态 `main` 停在 `ecall` 前，`p/x $a0` 为系统调用号；
- `report/images/gdb-trap.png`：`__alltraps` 中 `bt` 显示 `trap → exception_handler → syscall`；
- `report/images/gdb-sret.png`：`__trapret` 处单步观察 `sret` 前后 `pc` 的变化。

---

### Challenge：Copy on Write（COW）

**负责人：** 2412386-唐港

#### 设计与实现

**需要新增/修改的接口：**

```c
// 新增（kern/mm/vmm.c 实现，kern/mm/vmm.h 声明）
int do_pgfault(struct mm_struct *mm, uint32_t error_code, uintptr_t addr);
// 修改
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
// 修改 kern/trap/trap.c 的 trap_dispatch：用户态 store/load 页错误交给 do_pgfault
// 新增用户态测试 user/cowtest.c
```

**核心思想：** fork 时不再复制页内容，而是把父进程的物理页**同时映射**给子进程，并把父子两侧 PTE 的写权限都清掉；任一进程写这一页时由 MMU 触发写保护异常，内核在这一刻才真正复制。判据只有一个：`struct Page.ref`——`ref == 1` 说明独占，可以就地恢复可写；`ref >= 2` 说明还与别人共享，必须复制。

**四处改动：**

1. `copy_range` 增加 `share` 分支：不分配页、不 `memcpy`，用 `page_insert(to, 父页, la, perm & ~PTE_W)` 把父页装进子页表（`page_insert` 内部会 `page_ref_inc`），成功后再把父进程的 PTE 也清掉 `PTE_W` 并 `tlb_invalidate`。顺序必须是「先建子映射、后改父权限」，否则 `page_insert` 失败时父进程会停在「只读且没有共享者」的状态。
2. `dup_mmap` 对每个 vma 调 `copy_range` 时把 `share` 传 1，其余逻辑不变。
3. `do_pgfault` 处理写保护缺页：`find_vma` 校验地址合法、校验 vma 可写、`get_pte` 取叶子项；`ref == 1` 时用 `pte_create(page2ppn(page), perm | PTE_W)` 就地恢复；`ref >= 2` 时 `alloc_page` + `memcpy` 整页 + `page_insert(mm->pgdir, npage, addr, perm | PTE_W)`，旧页的引用计数由 `page_insert` 替换旧映射时自动减 1。返回 0 时**不修改 `epc`**，用户态重新执行那条 store 指令。
4. `trap_dispatch` 在调用 `exception_handler` 之前拦截用户态 store/load 页错误交给 `do_pgfault`；返回非 0 时打印 trapframe 并置 `PF_EXITING`，复用 `trap()` 里已有的 `do_exit` 收尾逻辑。放在 `trap_dispatch` 而不是 `exception_handler`，是为了不与负责功能模块一的同学写同一个函数、避免合并冲突。

#### 状态转换

COW 下每一页只可能处于四种状态之一：

| 状态 | PTE_W | page_ref | 谁能写 |
|------|-------|----------|--------|
| S0 独占可写 | 1 | 1 | 本进程 |
| S1 共享只读 | 0 | ≥2 | 无人（写即缺页） |
| S2 复制中 | 0 | ≥2 | 仍无人（新页已分配并拷好，尚未插入） |
| S3 独立可写 | 1 | 1（新页） | 本进程（自己那一份） |

迁移关系：

- `fork`：父页 S0 → S1；子进程在同一物理页上从 S1 开始，`ref` 由 1 变 2。
- 写缺页且 `ref >= 2`：S1 → S2 → S3。新页 `ref = 1` 且可写，旧页 `ref` 减 1；若降到 1，另一个进程仍停在 S1，等它下次写缺页时才 S1 → S0。
- 写缺页且 `ref == 1`：S1 → S0，就地恢复 `PTE_W`，不复制、不分配。
- 进程退出：`exit_mmap` 逐页递减 `ref`，归零时由 `free_page` 回收。

其中 S2 是一个**瞬时中间态**：新页已经分配、内容已经拷完，但还没插入页表。这个状态存在的意义是把「分配失败」与「插入失败」两种错误分开处理——分配失败直接返回，插入失败则释放刚分配的新页，两种情况都不会破坏旧映射。

#### Dirty COW 分析

经典 Dirty COW（CVE-2016-5195）是「COW 判定与真正写入之间存在时间窗」：`get_user_pages` 拿到的是只读私有页的引用，随后 `madvise(MADV_DONTNEED)` 或 `write /proc/self/mem` 在这段窗口里让页变成可写，最终这次写落进了本该只读的共享页。

在本实验的单核、无抢占模型里，这个时间窗并不存在：缺页处理期间不会切走，`copy_range` 的两步（建子映射、清父权限）也不会被打断。所以 ucore 版的 COW 不会以「竞态」形式失效，它失效的方式是**引用计数失真**：

- 若 `copy_range` 的共享分支不走 `page_insert` 而直接手写 PTE，`ref` 会少加一次；
- 若 `do_pgfault` 复制完新页后又手动 `page_ref_dec` 一次，`ref` 会多减一次。

这两种错误都会让「共享只读」被误判为「独占」，于是 S1 → S0 就地恢复写权限，写操作直接落进共享页——与 Dirty COW 的最终效果（越权写入只读页）一致，但成因是记账错误而非时序竞争。

因此本实现把三条不变式作为正确性标准：

1. 共享页在父、子两侧的 PTE 都不得带 `PTE_W`；
2. `page_ref` 必须准确等于「当前映射该物理页的 PTE 数量」；
3. 复制完成、新页插入之前，旧页的引用计数不得降到 1。

对应的自检手段：断言 `dup_mmap` 之后 `page_ref == 2` 且两侧 PTE 都无 `PTE_W`；`do_pgfault` 之后旧页 `ref` 回到 1、新页 `ref == 1`；在 `ref == 1` 的路径上断言 `nr_free_pages()` 不变（证明确实没有分配新页）。

#### 测试用例

`user/cowtest.c`（新增）：

- 用一个 4KB 静态缓冲区（落在 `.bss`）先整块写满图案，确保该页真实存在且可写；
- `fork()` 后子进程修改首字节、读回校验、`exit(0)`；
- 父进程 `wait()` 后校验首字节仍是原图案（子进程的写没有穿透到父进程）；
- 父进程再写一次首字节（此时 `ref` 已降为 1，应走「就地恢复可写」这条路径）；
- 全部通过打印 `cowtest pass.`。

#### 验证情况

内核侧行为已用单元测试验证（在临时副本中手工构造页表、直接调用 `copy_range` 与 `do_pgfault`，断言页的引用计数与权限位）：

```
PROBE [1] after fork: shared Page, ref=2, both sides RO
PROBE [2] write fault on child: copied 4096B, old ref back to 1
PROBE [3] pages independent after copy
PROBE [4] write fault on parent at ref=1: in-place, no alloc
PROBE [5] error paths: no-vma / write-to-RO-vma / mm=NULL all rejected
PROBE COW: ALL OK
```

该测试覆盖：共享后同一物理页与 `ref == 2`、两侧均无 `PTE_W`；写缺页后新页内容一致、旧页 `ref` 回落到 1、空闲页数恰好少 1；父子页互不影响；`ref == 1` 时就地恢复且不分配；无 vma、写只读 vma、`mm == NULL` 三种非法情况均返回 `-E_INVAL`。

> **已完成**：整合后 `make grade` 实测 `Total Score: 130/130`，完整日志见 `report/make-grade.log`；终端截图见 `report/images/`（待补）。


---

## 五、测试与验证

**负责人：** 2412440-王朝阳

#### make qemu 运行结果

依次运行 `hello`、`exit`、`forktest`、`yield`、`spin` 等用户程序，串口输出均以 `all user-mode processes have quit.` 与 `init check memory pass.` 收尾；其中 `forktest` 额外打印 `forktest pass.`，说明 32 个并发子进程的创建、回收与内存统计都正确。

#### make grade 结果

```bash
cd /mnt/c/Users/23688/Desktop/lab5-submit/code
make grade QEMU=qemu-system-riscv64 GDB=gdb-multiarch
```

实测结果：

| 用例 | 结果 |
|------|------|
| hello / exit / waitkill / yield / badarg / spin / forktest 等 13 个用例 | 全部 `-check result: OK`、`-check output: OK` |
| **Total Score** | **130/130** |

完整日志见 `report/make-grade.log`；三个必做功能（创建、复制、退出）对应的用例均已通过。

#### 测试截图

> 截图待补（终端截图需在本机 `make qemu` / `make grade` 时手动截取），统一放在 `report/images/`：

1. `report/images/qemu-hello.png`：`make qemu` 下 hello 的用户态输出；
2. `report/images/qemu-forktest.png`：`forktest pass.` 与 `init check memory pass.`；
3. `report/images/grade-130.png`：`make grade` 末尾的 `Total Score: 130/130`。

---

## 六、实验总结与收获

### 对操作系统的理解

**负责人：** 2412440-王朝阳（主笔）；2413541-赖鸿毅、2412386-唐港 各提供 3 条

本节按模板要求写两部分：① 本实验重要知识点与 OS 原理知识点的含义、关系和差异；② OS 原理中很重要、但本实验没有对应上的知识点。

**（A 提供的 3 条，供汇总）**

1. **进程上下文 vs 中断上下文**：OS 原理里的「进程切换」强调保存/恢复执行现场；本实验里它被具体拆成 `trapframe`（用户现场）和 `struct context`（内核 callee-saved 现场）两套结构，`switch_to` 只负责后者，前者由 `__trapret` 负责。差异在于：本实验用 trapframe 统一了「异常返回」和「进程首次进入」两条路径。
2. **父子进程与僵尸态**：OS 原理中的僵尸态是「进程已结束但 PCB 未被回收」；本实验里它被实现为 `PROC_ZOMBIE` + `exit_code`，回收责任明确交给父进程的 `do_wait`，孤儿进程则过继给 `initproc`。这体现了「谁创建、谁回收」的资源管理原则。
3. **地址空间隔离与页表切换**：OS 原理强调每个进程有独立页表；本实验中 `mm->pgdir`（内核虚拟地址）与 `proc->pgdir`（物理地址）是两个不同的概念，写 `satp` 必须用后者，`sret` 前后页表不能混用——这是原理落地时才会遇到的细节。

**（B 提供的 3 条，供汇总）**

1. **写时复制 vs 地址空间抽象**：OS 原理里「进程拥有独立地址空间」由页表与 MMU 保证；COW 在这里做了一个例外——fork 后父子暂时共享物理页，通过清 `PTE_W` 把「隔离」推迟到写入那一刻才真正落地。差异在于：抽象上仍然「每个进程一份独立地址空间」，实现上却用一次缺页换掉一次整页拷贝，把复制的代价从 fork 时刻挪到了第一次写。
2. **页表项权限位 vs 内存保护机制**：OS 原理中的「保护」常被讲成「用户态不能访问内核地址」，落到硬件上就是 PTE 的 `PTE_U` / `PTE_W` 位加 MMU 的检查；本实验里 `PTE_U` 决定用户态能不能碰、`PTE_W` 决定能不能写，二者都是「把一次非法访问变成一次异常」的手段。差异在于：教材强调策略，实验里必须同时照顾策略（vma 的 `vm_flags`）与机制（PTE 位），前者用于判定访问是否合法、后者用于决定是否触发缺页。
3. **引用计数 vs 内核对象生命周期**：OS 原理里「资源被共享时要有归属计数」是通行设计；本实验用 `struct Page.ref` 承担这个角色，它同时决定 fork 之后该不该复制、`exit_mmap` 之后该不该回收。差异在于：教材把它当作一种技巧，而在这里它是 COW、`page_insert`/`page_remove`、`mm_count` 三套机制共同依赖的唯一真相来源，任何一处漏算都会变成内存泄漏或越权写入。


**（C 提供的 3 条，供汇总）**

1. **系统调用 vs 普通函数调用**：OS 原理把系统调用描述为「用户程序请求内核服务的唯一入口」；本实验里它被实现为一条 `ecall` 指令触发的同步异常，调用号放在 `a0`、参数放在 `a1~a5`、返回值仍写回 `a0`。差异在于：函数调用靠链接器确定地址，系统调用靠「寄存器传参 + 异常向量」跨越特权级，内核还必须用 `user_mem_check` 重新校验用户指针，不能信任用户传来的地址。
2. **陷入与返回 vs 过程调用**：OS 原理里的「用户态/内核态切换」在本实验落地为 `__alltraps` / `__trapret` 这对汇编例程：`trapframe` 是硬件与软件共同约定的「现场快照」，`sstatus.SPP` 决定 `sret` 回到哪一级，`sscratch` 负责在双态返回时交换栈顶。差异在于：普通过程调用由编译器保存 callee-saved 寄存器，而陷入/返回必须保存全部通用寄存器，因为用户代码不会遵守内核的调用约定。
3. **时钟中断与抢占式调度**：OS 原理里的「时间片轮转」在本实验表现为 S 态时钟中断：`interrupt_handler` 只做 `clock_set_next_event`、`ticks++` 和置 `need_resched`，真正的进程切换发生在 trap 返回路径调用 `schedule()`。差异在于：中断处理必须尽量短，不能在中断上下文里直接完成进程切换，否则会破坏当前进程的现场。

**（C 汇总：OS 原理中重要、但本实验未覆盖的知识点）**

- **页面置换与内存超额分配**：本实验只有按需调页与 COW，没有缺页率统计、页面置换算法（LRU/Clock）与 swap，物理内存耗尽时只能 panic。
- **文件系统与持久化 I/O**：用户程序都通过 `load_icode` 从内存镜像加载，没有 VFS、inode、缓冲区缓存与块设备驱动。
- **多核与并发同步**：实验运行在单核 QEMU 上，关中断即可实现临界区，没有自旋锁、原子指令、内存屏障与多核调度。
- **信号与进程间通信**：只有 `fork/exec/wait/exit` 与管道雏形，没有信号、共享内存、消息队列等 IPC 机制。
- **安全与权限模型**：只有 `PTE_U` 这一层用户/内核隔离，没有 capability、用户 ID、访问控制与地址空间随机化。
- **调度策略的量化评估**：实现了 RR 调度与优先级字段，但没有吞吐量、响应时间、公平性等指标的测量与对比实验。


### AI 协作开发的经验

这一章的实现几乎全部借助 AI 完成，最大的体会是：**AI 写得出「看起来对」的代码，但写不对「这条路径上真正生效的寄存器」**。

- 有效做法一：把「硬约束」写进提示词，而不是等出问题再问。比如「`satp` 要物理地址」「`kernel_thread` 用 trapframe 不用 context」「`user_main` 必须带 `#ifdef TEST`」——这三条都是先踩坑、再写回提示词的。
- 有效做法二：每轮只让 AI 改一个函数、只输出注释位内的代码，避免它顺手重排整个文件（多个人并行改同一个 `proc.c` 时尤其重要）。
- 有效做法三：用编译和运行结果当「判据」，而不是靠读代码判断对错。`make obj/...` 能立刻暴露声明/类型问题，`make qemu` 能暴露页表和调度问题，两者互补。
- 一个提醒：AI 对「lab4 的旧代码能否直接搬到 lab5」这类问题会给出看似合理的建议，但必须自己核对头文件字段（`trapframe` 的 `tval`、`proc_struct` 的 `wait_state` 等），否则会出现大量隐式声明的 warning。

**（B 的补充：功能模块三与 COW）**

这一部分最大的体会是：**AI 能把「逻辑链路」写对，但「物理链路」写错时，编译和肉眼都发现不了**。COW 一共不到 150 行，`ref` 多算一次、`PTE_W` 少清一边，代码依然编译通过、甚至能跑完 `forktest`，只有靠断言 `page_ref` 与 `PTE_W` 的具体取值才能定位。所以我的做法是：每写完一块就构造一个「不依赖其它模块」的单元测试——手工造 `mm` 与页表、直接调用 `copy_range` / `do_pgfault`、断言页的引用计数与权限位，挂在 `vmm_init()` 之后跑一次就停。这比等三个模块都写完再联调要快得多，也把「这是谁的 bug」界定得很清楚。

另一个有效做法是**把「不许动哪些函数」写进提示词**。多人并行改同一批文件时，AI 很容易顺手「优化」`page_insert` 或 `mm_map`，这些改动在别人的分支上会变成难以定位的回归；把「不得修改的既有函数」列成清单，能挡掉大部分这类问题。

**（C 的补充：功能模块一、gdb 分支任务与测试）**

我的体会是：**AI 很擅长把「机制」写出来，但不擅长判断「这条机制在这个工程里是否真的生效」**。功能模块一的三个文件里，`RESTORE_ALL` 的双态处理、`epc += 4`、`sys_fork` 的 `stack` 参数，AI 第一版都能写对大半，但真正让它们生效的是编译门禁和 gdb 单步：例如 `exception_handler` 写成 `static` 时编译完全通过，只有链接 `tools/test_lab5.c` 才暴露；`RESTORE_ALL` 无条件写 `sscratch` 时 `exit` 也能跑通，只有内核态被时钟中断嵌套时才会踩坏内核栈。

另一个有效做法是**把「可观测证据」喂给 AI**：定位 `forktest` 的页数断言失败时，我把 `DBG` 打印、`addr2line` 反解出的 `__slob_get_free_pages` 调用点、以及 `free_list` 快照一起贴给 AI，它才能判断出「少的 3 页是 SLOB arena 扩容、不是对象泄漏」，而不是继续在 `do_fork` 里猜。反过来，只说「forktest 挂了」得到的建议基本都是无效猜测。

一个提醒：AI 容易把「编译通过 / 单个用例通过」当成完成，最终必须自己跑 `make grade` 并核对 `Total Score`；本次整合后的 130/130 就是这样一轮轮跑出来的。

---

## 附录：源码位置

| 内容 | 位置 |
|------|------|
| 内核代码 | `code/` |
| 本报告 | `report/report.md` |
| 提示词原文 | `report/prompt.md`（功能模块三 + COW 的完整提示词） |
| 测试截图 | `report/images/`（待补）；实测日志 `report/make-grade.log` |
