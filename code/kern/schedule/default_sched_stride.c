#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>
#include <stdio.h>

//lab6 function3 2412386
// Stride Scheduling：
//   stride 表示“调度权”：每被调度一次，进程的 stride 就前进 BIG_STRIDE / priority。
//   pass 是理论上的“虚拟时间”，stride 可看作 pass 的放大版本；stride 越小说明该进程
//   越“欠”CPU，应优先被调度。优先级越高，步长越小，前进越慢，被选中的次数就越多。
//   所有 stride 都从 0 出发，因此无需额外的调度次数计数器，比较 stride 即可得到公平顺序。
#define BIG_STRIDE 0x7FFFFFFF

// proc_stride_comp_f - 斜堆比较函数：stride 小者优先级更高（返回 -1）
static int
proc_stride_comp_f(void *a, void *b)
{
    struct proc_struct *p = le2proc(a, lab6_run_pool);
    struct proc_struct *q = le2proc(b, lab6_run_pool);

    // 为什么用 (int32_t) 相减而不是直接比较 uint32_t：
    // stride 会随调度不断累加并回绕，直接比大小在回绕后会选错进程；
    // 把差值按有符号 32 位解释，可以正确处理“跨过 2^32 回绕”的循环序。
    // 这也是 BIG_STRIDE 必须 < 2^31 的原因：保证任意两个 stride 的差不会因
    // 转成 int32_t 而符号翻转。
    int32_t cmp = (int32_t)(p->lab6_stride - q->lab6_stride);
    if (cmp < 0)
    {
        return -1;
    }
    else if (cmp > 0)
    {
        return 1;
    }
    else
    {
        return 0;
    }
}

// stride_init - 把运行队列初始化为空容器
static void
stride_init(struct run_queue *rq)
{
    assert(rq != NULL);
    list_init(&(rq->run_list));   // 链表头自指
    rq->lab6_run_pool = NULL;     // 斜堆为空
    rq->proc_num = 0;             // 就绪进程数为 0
    // 必须补上这一行：rq 可能是 memset 清零的内存，若保持 0，
    // enqueue 会把每个进程的时间片重置成 0，进程一入队就被认为时间片耗尽。
    rq->max_time_slice = MAX_TIME_SLICE;
}

// stride_enqueue - 把进程插入斜堆（就绪队列）
static void
stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq != NULL && proc != NULL);

    // 优先级兜底：pick_next 里要算 BIG_STRIDE / priority，0 会除零
    if (proc->lab6_priority == 0)
    {
        proc->lab6_priority = 1;
    }

    // 时间片：耗尽（<=0）或异常偏大时重置；还有剩余则保留，
    // 让进程把本轮没用完的时间片继续用完，Stride 的公平性依赖这一点。
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
    {
        proc->time_slice = rq->max_time_slice;
    }

    // 不要自己调 skew_heap_init：insert 内部会对结点做 init，
    // 手动再 init 会清掉已有的父子指针却仍把结点留在堆里，破坏堆结构。
    rq->lab6_run_pool =
        skew_heap_insert(rq->lab6_run_pool, &(proc->lab6_run_pool), proc_stride_comp_f);

    proc->rq = rq; // 记住所属运行队列，dequeue 时据此归还
    rq->proc_num++;
}

// stride_dequeue - 把进程从斜堆中摘除
static void
stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq != NULL && proc != NULL);
    assert(rq->proc_num > 0); // 防止重复出队把计数减成负数

    // remove 返回删除后的新堆顶（删空时为 NULL），必须写回 rq->lab6_run_pool，
    // 否则运行队列仍指向已摘除的结点，后续 merge/remove 全部失效。
    rq->lab6_run_pool =
        skew_heap_remove(rq->lab6_run_pool, &(proc->lab6_run_pool), proc_stride_comp_f);

    proc->rq = NULL; // 不再属于任何运行队列，避免悬空指针与重复出队
    rq->proc_num--;
}

// stride_pick_next - 选择 stride 最小的进程，并推进它的 stride
static struct proc_struct *
stride_pick_next(struct run_queue *rq)
{
    assert(rq != NULL);

    if (rq->lab6_run_pool == NULL)
    {
        // 堆空说明没有就绪进程，返回 NULL，由框架跑 idleproc
        return NULL;
    }

    // 斜堆顶即 stride 最小的进程（比较函数保证）
    struct proc_struct *proc = le2proc(rq->lab6_run_pool, lab6_run_pool);

    // 为什么在 pick_next 里累加、而不是 enqueue：
    // stride 的语义是“每获得一次 CPU 就前进一个步长”，一次调度只推进一次；
    // 放在 enqueue 会让进程还没被选中 stride 就变了，比例整体偏移，且单测会在
    // pick_next 之后立刻断言 stride > 0。
    if (proc->lab6_priority == 0)
    {
        // 兜底最低优先级：等价于 priority=1；同时避免除零
        proc->lab6_stride += BIG_STRIDE;
    }
    else
    {
        proc->lab6_stride += BIG_STRIDE / proc->lab6_priority;
    }

    // 只“选 + 记账”，不从堆里删除：真正开始运行新进程时框架会调 dequeue
    return proc;
}

// stride_proc_tick - 每个时钟 tick 递减当前进程的时间片
static void
stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != NULL);

    if (proc->time_slice > 0)
    {
        proc->time_slice--;
        if (proc->time_slice == 0)
        {
            proc->need_resched = 1; // 时间片用完，请求重新调度
        }
    }
    else
    {
        // 已经为 0 或负值（异常），尽快换下，别让它继续占着 CPU
        proc->need_resched = 1;
    }

    // 只递减并置标志，绝不能在这里调 schedule()：中断上下文里切栈会崩。
    // 也不在这里改 stride：stride 只在 pick_next 里推进一次调度一次。
}

// stride_sched_class - 把 5 个接口接入调度框架
struct sched_class stride_sched_class = {
    .name = "stride_scheduler",
    .init = stride_init,
    .enqueue = stride_enqueue,
    .dequeue = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
