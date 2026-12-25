/* Host tests compile the real scheduler implementations and supplied tests. */
#include <proc.h>
#include <sched.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <default_sched.h>
struct proc_struct *idleproc = NULL, *current = NULL, *initproc = NULL;
extern int printf(const char *, ...);
extern void exit(int) __attribute__((noreturn));
void __panic(const char *file, int line, const char *fmt, ...)
{ printf("FAIL %s:%d\n", file, line); exit(1); }
int cprintf(const char *fmt, ...) { return printf("scheduler check passed\n"); }
#include "../tools/test_lab6.c"
static void prepare(struct proc_struct *p, unsigned priority)
{
    memset(p, 0, sizeof(*p));
    list_init(&p->run_link);
    skew_heap_init(&p->lab6_run_pool);
    p->lab6_priority = priority;
}
int main(void)
{
    test_lab6_rr_scheduler(); test_lab6_stride_scheduler();
    struct run_queue rq;
    struct proc_struct p[5];
    default_sched_class.init(&rq);
    assert(default_sched_class.pick_next(&rq) == NULL);
    for (int i=0; i<5; i++) { prepare(&p[i],i+1); default_sched_class.enqueue(&rq,&p[i]); }
    for (int i=0; i<100; i++) {
        struct proc_struct *n=default_sched_class.pick_next(&rq);
        assert(n==&p[i%5]); default_sched_class.dequeue(&rq,n);
        default_sched_class.enqueue(&rq,n);
    }
    stride_sched_class.init(&rq);
    unsigned count[5]={0};
    for(int i=0;i<5;i++) { prepare(&p[i],i+1); stride_sched_class.enqueue(&rq,&p[i]); }
    for(int i=0;i<150000;i++) {
        struct proc_struct *n=stride_sched_class.pick_next(&rq);
        stride_sched_class.dequeue(&rq,n); count[n-p]++;
        stride_sched_class.enqueue(&rq,n);
    }
    for(int i=0;i<5;i++) {
        printf("priority %d: %u selections\n",i+1,count[i]);
        int delta=(int)count[i]-(i+1)*10000;
        assert(delta >= -5 && delta <= 5);
        stride_sched_class.dequeue(&rq,&p[i]);
    }
    assert(rq.proc_num==0 && rq.lab6_run_pool==NULL);
    prepare(&p[0],0); prepare(&p[1],0xffffffffU);
    stride_sched_class.enqueue(&rq,&p[0]);
    assert(stride_sched_class.pick_next(&rq)==&p[0]);
    stride_sched_class.dequeue(&rq,&p[0]);
    stride_sched_class.enqueue(&rq,&p[1]);
    assert(stride_sched_class.pick_next(&rq)==&p[1] && p[1].lab6_stride==1);
    stride_sched_class.dequeue(&rq,&p[1]);
    prepare(&p[0],1);prepare(&p[1],1);
    p[0].lab6_stride=0xfffffff0U; p[1].lab6_stride=16;
    stride_sched_class.enqueue(&rq,&p[0]);stride_sched_class.enqueue(&rq,&p[1]);
    assert(stride_sched_class.pick_next(&rq)==&p[0]);
    printf("ALL SCHEDULER TESTS PASSED\n");
    return 0;
}
