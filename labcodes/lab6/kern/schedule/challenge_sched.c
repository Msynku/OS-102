#include <defs.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

static void queue_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
    rq->lab6_run_pool = NULL;
}

static void queue_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != idleproc && proc->rq == NULL && list_empty(&proc->run_link));
    list_add_before(&rq->run_list, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}

static void queue_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0 && !list_empty(&proc->run_link));
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *fifo_pick(struct run_queue *rq)
{
    return list_empty(&rq->run_list) ? NULL :
           le2proc(list_next(&rq->run_list), run_link);
}

static uint32_t estimate(const struct proc_struct *proc)
{
    return proc->lab6_priority ? proc->lab6_priority : 1;
}

static uint32_t remaining(const struct proc_struct *proc)
{
    uint32_t total = estimate(proc);
    /* An underestimated runnable job still needs at least one tick. */
    return proc->challenge_service_ticks < total ?
           total - proc->challenge_service_ticks : 1;
}

static uint32_t priority_key(const struct proc_struct *proc)
{
    return ~estimate(proc);
}

static struct proc_struct *pick_min(struct run_queue *rq,
                                   uint32_t (*key)(const struct proc_struct *))
{
    struct proc_struct *best = NULL;
    list_entry_t *head = &rq->run_list;
    for (list_entry_t *node = list_next(head); node != head; node = list_next(node)) {
        struct proc_struct *proc = le2proc(node, run_link);
        if (best == NULL || key(proc) < key(best))
            best = proc;
    }
    return best;
}

static struct proc_struct *sjf_pick(struct run_queue *rq)
{
    return pick_min(rq, estimate);
}

static struct proc_struct *srtf_pick(struct run_queue *rq)
{
    return pick_min(rq, remaining);
}

static struct proc_struct *priority_pick(struct run_queue *rq)
{
    return pick_min(rq, priority_key);
}

static void nonpreemptive_tick(struct run_queue *rq, struct proc_struct *proc)
{
    /* Exit, blocking and yield still go through the common scheduler. */
}

static void srtf_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->challenge_service_ticks != (uint32_t)-1)
        proc->challenge_service_ticks++;
    struct proc_struct *next = srtf_pick(rq);
    if (next != NULL && remaining(next) < remaining(proc))
        proc->need_resched = 1;
}

struct sched_class fifo_sched_class = {
    .name = "FIFO_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = fifo_pick, .proc_tick = nonpreemptive_tick,
};

struct sched_class sjf_sched_class = {
    .name = "SJF_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = sjf_pick, .proc_tick = nonpreemptive_tick,
};

struct sched_class srtf_sched_class = {
    .name = "SRTF_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = srtf_pick, .proc_tick = srtf_tick,
};

struct sched_class priority_sched_class = {
    .name = "priority_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = priority_pick, .proc_tick = nonpreemptive_tick,
};
