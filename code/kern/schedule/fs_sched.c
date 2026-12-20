#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <sched.h>
#include <default_sched.h>

/*
 * lab6 Challenge1 (2412440): FIFO / SJF 调度类
 *
 * 两个调度类都复用 run_queue 中的 run_list 作为就绪队列，
 * 由于 Makefile 的 KSRCDIR 已包含 kern/schedule，本文件会被自动编译。
 * 默认不启用；需要对比实验时把 sched.c 中 sched_init() 里的
 * sched_class 改为 &FIFO_sched_class 或 &SJF_sched_class 即可。
 */

/* ===================== FIFO（先来先服务，非抢占） ===================== */

static void
FIFO_init(struct run_queue *rq)
{
    assert(rq != NULL);
    list_init(&(rq->run_list));
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
}

static void
FIFO_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq != NULL && proc != NULL);
    assert(list_empty(&(proc->run_link)));

    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
    {
        proc->time_slice = rq->max_time_slice;
    }
    // 尾插：严格按到达（入队）顺序排队
    list_add_before(&(rq->run_list), &(proc->run_link));
    proc->rq = rq;
    rq->proc_num++;
}

static void
FIFO_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq != NULL && proc != NULL);
    assert(!list_empty(&(proc->run_link)));
    assert(rq->proc_num > 0);

    list_del_init(&(proc->run_link));
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
FIFO_pick_next(struct run_queue *rq)
{
    assert(rq != NULL);
    list_entry_t *le = list_next(&(rq->run_list));
    if (le == &(rq->run_list))
    {
        return NULL;
    }
    // 取队首（最早入队者）
    return le2proc(le, run_link);
}

static void
FIFO_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != NULL);
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    // FIFO 为非抢占调度：时间片耗尽也不置 need_resched，
    // 进程会一直运行到主动 yield/exit/阻塞
}

struct sched_class FIFO_sched_class = {
    .name = "FIFO_scheduler",
    .init = FIFO_init,
    .enqueue = FIFO_enqueue,
    .dequeue = FIFO_dequeue,
    .pick_next = FIFO_pick_next,
    .proc_tick = FIFO_proc_tick,
};

/* ===================== SJF（短作业优先，非抢占） ===================== */
/*
 * 预计执行长度用 proc->lab6_priority 表示（由 sys_lab6_set_priority 设置）：
 * lab6_priority 越小代表预计运行时间越短，因此 pick_next 每次选出
 * lab6_priority 最小的就绪进程；若相同则按入队顺序（队首优先）打破平局。
 */

static void
SJF_init(struct run_queue *rq)
{
    assert(rq != NULL);
    list_init(&(rq->run_list));
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
}

static void
SJF_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq != NULL && proc != NULL);
    assert(list_empty(&(proc->run_link)));

    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
    {
        proc->time_slice = rq->max_time_slice;
    }
    // lab6_priority 为 0 时视为最低优先级（预计长度最大），兜底为 1
    if (proc->lab6_priority == 0)
    {
        proc->lab6_priority = 1;
    }
    list_add_before(&(rq->run_list), &(proc->run_link));
    proc->rq = rq;
    rq->proc_num++;
}

static void
SJF_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq != NULL && proc != NULL);
    assert(!list_empty(&(proc->run_link)));
    assert(rq->proc_num > 0);

    list_del_init(&(proc->run_link));
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
SJF_pick_next(struct run_queue *rq)
{
    assert(rq != NULL);
    list_entry_t *le = list_next(&(rq->run_list));
    if (le == &(rq->run_list))
    {
        return NULL;
    }

    struct proc_struct *best = le2proc(le, run_link);
    for (le = list_next(le); le != &(rq->run_list); le = list_next(le))
    {
        struct proc_struct *proc = le2proc(le, run_link);
        // 严格小于：相同预计长度时保留先入队者，FIFO 打破平局
        if (proc->lab6_priority < best->lab6_priority)
        {
            best = proc;
        }
    }
    return best;
}

static void
SJF_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != NULL);
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    // 非抢占 SJF：不置 need_resched，当前进程主动让出后再重新选最小作业
}

struct sched_class SJF_sched_class = {
    .name = "SJF_scheduler",
    .init = SJF_init,
    .enqueue = SJF_enqueue,
    .dequeue = SJF_dequeue,
    .pick_next = SJF_pick_next,
    .proc_tick = SJF_proc_tick,
};
