# 操作系统实验报告

## 实验基本信息

| 项目 | 内容 |
|------|------|
| **实验名称** | Lab 5: 用户程序 |
| **小组成员** | 2413541-赖鸿毅、[待填-姓名]、[待填-姓名] |
| **完成日期** | [提交前填写] |

### 小组分工

**练习如何分工？**

| 成员 | 负责的练习/模块 |
|------|----------------|
| 2413541-赖鸿毅 | 功能模块二（创建加载第一个用户进程）、功能模块四（退出/让出/终止）、lab3/lab4 中进程相关的回填 |
| [待填-姓名] | 功能模块三（复制用户进程）、lab2/lab4 内存管理回填、Challenge（COW） |
| [待填-姓名] | 功能模块一（用户态系统调用）、lab3 异常入口与返回、分支任务（gdb 调试） |

**实验报告如何分工？**

- 2413541-赖鸿毅：实验目的、整体逻辑分析、功能模块二/四、AI 协作经验、统稿
- [待填-姓名]：功能模块三、Challenge（COW）
- [待填-姓名]：功能模块一、分支任务、测试截图、知识点与 OS 原理对照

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
| [待填-姓名] | [待填] | [待填] | |
| [待填-姓名] | [待填] | [待填] | |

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

**负责人：** [待填-姓名]

> **TODO（C）**：本模块由负责功能模块一的同学撰写，需包含：`exception_handler` / `syscall` / 9 个 `sys_*` 的函数签名、功能说明、最终提示词、实现迭代过程（含遇到的问题与解决策略）。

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

**负责人：** [待填-姓名]

> **TODO（B）**：本模块由负责功能模块三的同学撰写，需包含：`do_fork` / `copy_mm` / `dup_mmap` / `copy_range` 的函数签名、功能说明、最终提示词、实现迭代过程。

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

**负责人：** [待填-姓名]

> **TODO（C）**：本模块由负责分支任务的同学撰写，需包含：`make debug` + `make gdb` 的操作步骤、`add-symbol-file obj/__user_exit.out`、在 `ecall` 前停住观察、qemu 侧 gdb 跟踪 `ecall`/`sret`、qemu 源码中的关键流程、TCG 翻译说明、以及调试过程中的截图与踩坑记录。

---

### Challenge：Copy on Write（COW）

**负责人：** [待填-姓名]

> **TODO（B）**：本模块由负责 Challenge 的同学撰写，需包含：COW 的实现代码与测试用例、共享页/只读页/缺页复制的状态转换（有限状态机说明）、以及参考 Dirty COW 的竞态分析与修复说明。

---

## 五、测试与验证

**负责人：** [待填-姓名]

> **TODO（C）**：本节由负责测试截图的同学撰写，需要：
> 1. `make qemu` 运行成功的输出截图（若干个用户程序：hello、exit、forktest、yield、spin 等）；
> 2. `make grade` 的完整输出截图（应有 `Total Score: 130/130`）；
> 3. 截图统一放在 `report/images/` 下，并在下面按顺序引用。

**测试截图：**

![测试结果截图](./images/test_result.png)

---

## 六、实验总结与收获

### 对操作系统的理解

**负责人：** [待填-姓名]（主笔）；2413541-赖鸿毅 提供以下 3 条

> **TODO（C）**：本节由负责知识点对照的同学汇总，需要按模板要求写两部分：① 本实验重要知识点与 OS 原理知识点的含义、关系和差异；② OS 原理中很重要、但本实验没有对应上的知识点。

**（A 提供的 3 条，供汇总）**

1. **进程上下文 vs 中断上下文**：OS 原理里的「进程切换」强调保存/恢复执行现场；本实验里它被具体拆成 `trapframe`（用户现场）和 `struct context`（内核 callee-saved 现场）两套结构，`switch_to` 只负责后者，前者由 `__trapret` 负责。差异在于：本实验用 trapframe 统一了「异常返回」和「进程首次进入」两条路径。
2. **父子进程与僵尸态**：OS 原理中的僵尸态是「进程已结束但 PCB 未被回收」；本实验里它被实现为 `PROC_ZOMBIE` + `exit_code`，回收责任明确交给父进程的 `do_wait`，孤儿进程则过继给 `initproc`。这体现了「谁创建、谁回收」的资源管理原则。
3. **地址空间隔离与页表切换**：OS 原理强调每个进程有独立页表；本实验中 `mm->pgdir`（内核虚拟地址）与 `proc->pgdir`（物理地址）是两个不同的概念，写 `satp` 必须用后者，`sret` 前后页表不能混用——这是原理落地时才会遇到的细节。

### AI 协作开发的经验

这一章的实现几乎全部借助 AI 完成，最大的体会是：**AI 写得出「看起来对」的代码，但写不对「这条路径上真正生效的寄存器」**。

- 有效做法一：把「硬约束」写进提示词，而不是等出问题再问。比如「`satp` 要物理地址」「`kernel_thread` 用 trapframe 不用 context」「`user_main` 必须带 `#ifdef TEST`」——这三条都是先踩坑、再写回提示词的。
- 有效做法二：每轮只让 AI 改一个函数、只输出注释位内的代码，避免它顺手重排整个文件（多个人并行改同一个 `proc.c` 时尤其重要）。
- 有效做法三：用编译和运行结果当「判据」，而不是靠读代码判断对错。`make obj/...` 能立刻暴露声明/类型问题，`make qemu` 能暴露页表和调度问题，两者互补。
- 一个提醒：AI 对「lab4 的旧代码能否直接搬到 lab5」这类问题会给出看似合理的建议，但必须自己核对头文件字段（`trapframe` 的 `tval`、`proc_struct` 的 `wait_state` 等），否则会出现大量隐式声明的 warning。

> **TODO（B/C）**：各自补充一段与 AI 协作的实际经验。

---

## 附录：源码位置

| 内容 | 位置 |
|------|------|
| 内核代码 | `code/` |
| 本报告 | `report/report.md` |
| 测试截图 | `report/images/`（待补） |
