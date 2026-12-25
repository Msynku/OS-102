#include <proc.h>
#include <default_sched.h>
#include <assert.h>
#include <string.h>

extern int printf(const char *, ...);
extern void exit(int) __attribute__((noreturn));
struct proc_struct *idleproc;

void __panic(const char *file, int line, const char *fmt, ...)
{
    printf("Assertion failed at %s:%d\n", file, line);
    exit(1);
}

#define JOBS 4

struct job_spec {
    int arrival, duration;
    unsigned weight, estimate;
};

struct job {
    struct proc_struct proc;
    int remaining, first, finish;
};

struct result {
    int response, waiting, turnaround, changes;
    int first[JOBS], finish[JOBS];
};

static struct result run(struct sched_class *policy, const struct job_spec *spec)
{
    struct run_queue queue;
    struct job jobs[JOBS];
    struct result result = {0};
    struct proc_struct *running = NULL, *previous = NULL;
    int done = 0;
    memset(jobs, 0, sizeof(jobs));
    policy->init(&queue);
    assert(policy->pick_next(&queue) == NULL);

    for (int i = 0; i < JOBS; i++) {
        jobs[i].remaining = spec[i].duration;
        jobs[i].first = -1;
        jobs[i].proc.lab6_priority =
            policy == &sjf_sched_class || policy == &srtf_sched_class ?
            spec[i].estimate : spec[i].weight;
        list_init(&jobs[i].proc.run_link);
        skew_heap_init(&jobs[i].proc.lab6_run_pool);
    }
    for (int tick = 0; done < JOBS; tick++) {
        assert(tick < 1000);
        for (int i = 0; i < JOBS; i++)
            if (spec[i].arrival == tick)
                policy->enqueue(&queue, &jobs[i].proc);

        if (running == NULL || running->need_resched) {
            if (running != NULL) {
                running->need_resched = 0;
                policy->enqueue(&queue, running);
            }
            running = policy->pick_next(&queue);
            if (running != NULL)
                policy->dequeue(&queue, running);
        }
        if (running == NULL) {
            previous = NULL;
            continue;
        }
        if (previous != NULL && previous != running)
            result.changes++;
        previous = running;
        struct job *job = to_struct(running, struct job, proc);
        if (job->first < 0)
            job->first = tick;
        policy->proc_tick(&queue, running);
        if (--job->remaining == 0) {
            job->finish = tick + 1;
            running = NULL;
            done++;
        }
    }
    assert(queue.proc_num == 0 && list_empty(&queue.run_list));
    assert(queue.lab6_run_pool == NULL);
    for (int i = 0; i < JOBS; i++) {
        assert(jobs[i].proc.rq == NULL);
        result.first[i] = jobs[i].first;
        result.finish[i] = jobs[i].finish;
        int turnaround = jobs[i].finish - spec[i].arrival;
        result.response += jobs[i].first - spec[i].arrival;
        result.turnaround += turnaround;
        result.waiting += turnaround - spec[i].duration;
    }
    return result;
}

int main(void)
{
    const struct job_spec cases[][JOBS] = {
        {{0, 18, 1, 18}, {0, 3, 4, 3}, {0, 2, 2, 2}, {0, 1, 3, 1}},
        {{0, 18, 1, 18}, {2, 3, 4, 3}, {4, 2, 2, 2}, {6, 1, 3, 1}},
        {{0, 18, 1, 1}, {0, 3, 4, 3}, {0, 2, 2, 2}, {0, 1, 3, 18}},
        {{0, 4, 1, 4}, {0, 4, 1, 4}, {12, 4, 1, 4}, {12, 4, 1, 4}},
    };
    const char *labels[] = {"batch", "staggered", "bad_estimate", "tied_with_idle"};
    struct sched_class *policies[] = {
        &fifo_sched_class, &sjf_sched_class, &srtf_sched_class,
        &priority_sched_class, &default_sched_class, &stride_sched_class,
    };
    printf("case,policy,mean_response,mean_wait,mean_turnaround,switches\n");
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 6; j++) {
            struct result v = run(policies[j], cases[i]);
            if (i == 0 && j == 0)
                assert(v.finish[0] == 18 && v.finish[3] == 24);
            if (i == 0 && j == 1)
                assert(v.finish[3] == 1 && v.finish[0] == 24);
            if (i == 1 && j == 1)
                assert(v.finish[0] == 18);
            if (i == 1 && j == 2)
                assert(v.finish[0] == 24 && v.first[1] == 3);
            if (i == 0 && j == 3)
                assert(v.first[1] == 0 && v.first[3] == 3);
            if (i == 2 && (j == 1 || j == 2))
                assert(v.finish[0] == 18);
            if (i == 3 && j < 5)
                assert(v.first[0] == 0 && v.first[1] == 4 && v.first[2] == 12);
            printf("%s,%s,%.2f,%.2f,%.2f,%d\n", labels[i], policies[j]->name,
                   (double)v.response / JOBS, (double)v.waiting / JOBS,
                   (double)v.turnaround / JOBS, v.changes);
        }
    }
    return 0;
}
