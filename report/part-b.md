# Lab 6 报告草稿 —— B 部分（2412386 唐港）

> 本文件是 `report/report.md` 中由 B 撰写的章节草稿，标题层级与模板一致，C 只需按序拼接。
> 待 C 补齐的地方用 `【待 G2 补：…】` 标出（`make grade` 输出、`make build-priority` 现象）。
> B 负责的文件：`kern/mm/default_pmm.c`、`kern/mm/pmm.c`、`kern/mm/vmm.c`、`kern/mm/vmm.h`、
> `kern/schedule/default_sched_stride.c`、`report/part-b.md`。

---

## 二、实验环境（B 对应的行）

| 成员 | AI 编程工具 | 底层模型 | 备注 |
|------|------------|---------|------|
| 2412386-唐港 | DeepSeek Harness（终端 Agent） | deepseek-flash | 负责物理内存/虚拟内存回填与 Stride 调度类；回填前先用 `git show lab5:code/kern/mm/…` 与 lab6 框架逐函数比对，Stride 用四段式提示词（[PROMPT]/[RELY]/[GUARANTEE]/[SPECIFICATION]）生成 |

工具链实测：`riscv64-unknown-elf-gcc 10.2.0`（`/opt/riscv/bin`）、`qemu-system-riscv64 4.1.1`、
`python3 3.12`；本机**没有** `gdb-multiarch`，有 `riscv64-unknown-elf-gdb`，因此 `make grade`
直接执行即可，不需要额外传 `GDB=`。

---

## 四、实验内容与实现

### 功能模块：Stride Scheduling（模块三）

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

【待 G2 补：`make grade` 的 `[Test Stride Scheduler] PASS` 与 `Total Score` 输出】
【待 G2 补：`make build-priority` 下 `sched result` 与各子进程 acc 的实拍输出/截图】

**最终结果：**

- ✅ `default_sched_stride.c` 从空文件补成 165 行，6 个函数 + `BIG_STRIDE` + `stride_sched_class` 齐全
- ✅ `//lab6 function3` 标记保留，`YOUR CODE` 已替换为 `2412386`
- ✅ 编译 0 error 0 warning；未引入任何对 `current` / `proc_list` / `idleproc` 的依赖
- ⏳ 运行级 PASS 等 G2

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

### 附：前序内存回填（lab2 / lab4 / lab5，B 负责部分）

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

### 练习：调度算法切换机制（Q6）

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
9. **进程创建/切换的完整路径**（A 供一段，C 汇总时插入）：
   【待 A 补：`do_fork → copy_mm → dup_mmap → copy_range` 与 `switch_to` 的上下文切换细节，
   说明"调度决策"和"上下文切换"是两件事】

### 6.3 AI 协作经验（B 段，交 C 汇总）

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

---

## B 部分自检

- [x] `//lab2`、`//lab4`、`//lab5` 标记全部保留（`default_pmm.c` 1 处、`pmm.c` 3 处、`vmm.c` 1 处）
- [x] `//lab6 function3` 标记保留，`YOUR CODE` 已替换为 `2412386`
- [x] 未改动 `proc.h` / `sched.h` / `skew_heap.h` / `pmm.h`；`vmm.h` 只新增 `do_pgfault` 一行
- [x] 四个文件单独编译 0 error 0 warning
- [ ] `make grade` 60/60 与 `build-priority` 现象（等 G2）
