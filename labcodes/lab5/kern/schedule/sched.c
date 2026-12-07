// 文件导读：简单轮转调度器。proc.c 创建并登记进程，wakeup_proc 将其置为
// 可运行，schedule 扫描全局进程链表并通过 proc_run 切换页表和内核上下文。
// 先读 wakeup_proc，再读 schedule；状态和链表字段定义在 process/proc.h。
#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>

// 输入为待唤醒 PCB；禁止唤醒僵尸，在本地中断保护下设为 RUNNABLE 并清等待状态。
// 例如 do_fork 调用后，新进程只是变得可被调度，并不会在本函数内立即执行。
void wakeup_proc(struct proc_struct *proc)
{
    assert(proc->state != PROC_ZOMBIE);
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        if (proc->state != PROC_RUNNABLE)
        {
            proc->state = PROC_RUNNABLE;
            proc->wait_state = 0;
        }
        else
        {
            warn("wakeup runnable process.\n");
        }
    }
    local_intr_restore(intr_flag);
}

//lab4 轮转调度。
// 从 current 的下一个链表项开始循环寻找 RUNNABLE 进程；找不到则选 idleproc。
// 例：链表 A→B→C，A 让出而 B 睡眠时选择 C；切换后 A 恢复运行才从 proc_run 返回。
void schedule(void)
{
    // ===== 1. 保护进程链表并清除当前进程的调度请求 =====
    bool intr_flag;
    local_intr_save(intr_flag);
    current->need_resched = 0;
    list_entry_t *last = (current == idleproc) ? &proc_list : &current->list_link;
    list_entry_t *le = last;
    struct proc_struct *next = NULL;
    // ===== 2. 最多环绕一周，跳过链表头和未就绪进程 =====
    do {
        le = list_next(le);
        if (le != &proc_list) {
            struct proc_struct *candidate = le2proc(le, list_link);
            if (candidate->state == PROC_RUNNABLE) {
                next = candidate;
                break;
            }
        }
    } while (le != last);
    // ===== 3. 没有候选时运行 idle；选到自己时无需切换上下文 =====
    if (next == NULL) next = idleproc;
    next->runs++;
    if (next != current) proc_run(next);
    local_intr_restore(intr_flag);
}
