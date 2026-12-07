// 文件导读：进程的创建、运行、程序装载和退出。
// 本文件是 Lab 5 进程管理的主线：内核先创建初始线程，再装载用户程序；
// 用户程序运行后，可以经系统调用创建子进程、等待子进程或结束自己。
//
// 与其他文件的关系：
// - proc.h 定义进程控制块 proc_struct，其中保存 PID、状态、父子关系等信息。
// - syscall/syscall.c 接收用户请求后，把 fork、exec、wait、exit 等工作交给这里。
// - mm/vmm.c 和 mm/pmm.c 管理用户地址空间与页面，供创建、装载和退出过程使用。
// - schedule/sched.c 负责选择可运行进程；trap/trapentry.S 负责恢复异常现场。
//
// 建议阅读顺序：先看 proc_init → init_main → user_main，了解第一个用户程序；
// 再看 do_fork → copy_mm / copy_thread，理解子进程；最后看 do_exit → do_wait。
// 其中 current 指向当前进程；用户进程进入内核处理请求时，
// 仍然是同一个进程，只是执行权限和所使用的栈发生了变化。
#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab4 线程切换与调度基础，按 Lab 5 的进程结构扩展。

//lab5 function2 2413905 马诗渊（负责人） update alloc_proc
// 创建尚未登记、尚不可运行的 PCB。do_fork 和 proc_init 以此为起点；
// 成功返回指针，内存不足返回 NULL。pid=-1 表示尚未分配编号，
// pgdir 暂指向启动页表，copy_mm 或 load_icode 可随后为用户进程换页表。
static struct proc_struct *alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc != NULL) {
        memset(proc, 0, sizeof(*proc));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
    }
    return proc;
}

// 将 CPU 从 current 切换到调度器选中的 proc；输入是目标 PCB。
// 例：A 调用 schedule 选中 B 后，保存 A 的内核上下文并恢复 B 的上下文；
// A 以后再次被选中，才从 switch_to 后继续，并恢复 A 切换前的中断状态。
void proc_run(struct proc_struct *proc)
{
    if (proc == current) return;
    // ===== 1. 保存原中断状态并切换当前进程、地址空间 =====
    bool intr_flag;
    local_intr_save(intr_flag);
    struct proc_struct *prev = current;
    current = proc;
    // satp 包含 Sv39 模式及根页表物理页号；切换后刷新旧地址翻译缓存。
    write_csr(satp, 0x8000000000000000ULL | (proc->pgdir >> RISCV_PGSHIFT));
    flush_tlb();
    // ===== 2. 保存旧内核上下文并恢复新上下文 =====
    // switch_to 返回到被恢复的进程，不一定立即返回发起本次切换的进程。
    switch_to(&prev->context, &proc->context);
    local_intr_restore(intr_flag);
}

// idleproc 的循环：need_resched 被设置时进入调度，本函数不返回。
void cpu_idle(void)
{
    for (;;) if (current->need_resched) schedule();
}


// set_proc_name - set the name of proc
// 复制源地址起始的 PROC_NAME_LEN 字节到 PCB 名称区，先清零以保留末尾结束符；
// 调用者应保证源地址可读取该长度，本函数不按字符串长度截断读取。
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
// 把 PCB 名称复制到静态缓冲区供打印；下一次调用会覆盖该缓冲区。
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
// 将新 PCB 加入全局链表和父亲的孩子链，并增加计数；由 do_fork 在临界区调用。
// 例：父原有孩子 A，新孩子 B 插到表头：父.cptr=B，B.optr=A，A.yptr=B。
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
// do_wait 回收孩子时撤销上述关系；若没有较新兄弟，proc 是父亲孩子链表头。
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
// do_fork 在中断保护区内调用，返回未使用的正 PID；last_pid 是上次候选，
// next_safe 记录当前扫描发现的、比候选大的最小已用 PID。
// 例：1、3 已用而候选为 2，扫描得到 next_safe=3，本次返回 2；
// 下一候选碰到 3 时重新扫描并避开它。到 MAX_PID 后从 1 回绕。
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    // ===== 1. 前进候选，越过上限则回绕并强制重新扫描 =====
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    // ===== 2. 安全区间用尽后遍历进程表，排除冲突并更新安全边界 =====
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}






// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
// 新进程第一次被切换到时进入此函数；将其 trapframe 交给汇编 forkrets，
// 后者恢复现场并通过 sret 开始执行，正常情况下不会返回到这里。
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
// 按 PID 散列登记 PCB，供 find_proc 按编号查找；调用方负责保护链表更新。
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
// 父进程回收孩子时移除 PID 散列项，使其不再被 find_proc 找到。
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
// 在 PID 对应桶中查找并返回 PCB，无效或不存在时返回 NULL，不改变进程状态。
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}

//lab5 function2 2413905 马诗渊（负责人） update kernel_thread
// 为内核函数 fn(arg) 构造初始现场，再借用 do_fork 创建执行实体。
// s0、s1 暂存入口与参数，epc 指向 kernel_thread_entry，SPP 表示返回内核态。
// 成功返回新 PID；例如 proc_init 以 init_main 为入口创建初始线程。
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
// 为 PCB 分配 KSTACKPAGE 个连续页并保存内核虚拟地址；成功 0，失败 -E_NO_MEM。
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
// 在内核栈不再使用时释放，如 do_fork 回滚或父进程 do_wait 回收。
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
// 分配根页表并复制启动页表中的内核映射；成功 0，失败 -E_NO_MEM。
// 用户映射随后由 dup_mmap 或 load_icode 建立。
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
// 用户映射和下级页表释放后，释放 mm 的根页表页。
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 2411938 唐源（负责人） update copy_mm
// do_fork 调用：父无用户 mm 时直接成功；CLONE_VM 时复用 mm；否则新建并复制。
// 成功返回 0，失败返回负错误码并回滚本函数建立的资源。
// 例：父有可写页面 A，普通 fork 分配子页 B 并复制内容；共享路径共用同一 mm。
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    // ===== 1. 根据父 mm 和标志选择无需处理、共享或独立复制 =====
    struct mm_struct *oldmm = current->mm;
    if (oldmm == NULL) return 0;
    struct mm_struct *mm = oldmm;
    if (!(clone_flags & CLONE_VM)) {
        mm = mm_create();
        if (mm == NULL) return -E_NO_MEM;
        if (setup_pgdir(mm) != 0) {
            mm_destroy(mm);
            return -E_NO_MEM;
        }
        // ===== 2. 复制合法区域和已映射页面；失败时撤销已建资源 =====
        lock_mm(oldmm);
        int ret = dup_mmap(mm, oldmm);
        unlock_mm(oldmm);
        if (ret != 0) {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
            return ret;
        }
    }
    // ===== 3. 增加 mm 使用计数并把根页表交给子 PCB =====
    // 无论新建还是共享，多一个进程使用 mm 都要计数；最后一个使用者负责释放。
    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}



//lab5 function2 2413905 马诗渊（负责人）
// do_fork 在新内核栈顶建立 trapframe 并准备首次切换，不在这里实际调度。
// tf 是调用者提供的现场；普通 fork 子进程从复制现场恢复，a0 被设为 0。
// context.ra 指向 forkret，首次切换时借助通用异常返回路径恢复该现场。
static void copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *proc->tf = *tf;
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = stack == 0 ? (uintptr_t)proc->tf : stack;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}


//lab5 function3 2411938 唐源（负责人）
// 函数导读：为当前进程创建一个子进程，并让它具备将来被调度的条件。
// 调用时机：用户 fork 经 syscall.c 的 sys_fork 进入这里；kernel_thread 也会
// 构造初始现场后调用这里，所以参数中的现场不一定来自用户态的 ecall。
//
// 参数：
// - clone_flags：创建选项。当前进程有用户地址空间时，CLONE_VM 表示共享它；
//   普通用户 fork 传 0，由 copy_mm 创建独立地址空间并复制已有用户页面。
// - stack：子进程恢复执行时使用的栈指针。普通 fork 传父进程保存的用户栈指针；
//   内核线程传 0，copy_thread 会使用子进程内核栈中的现场地址作为初始栈指针。
// - tf：调用方准备的 trapframe（保存寄存器等执行状态的现场），供子进程初始化。
// 返回：创建成功时，当前调用方得到子进程 PID；失败时返回负的错误码。
// 子进程不会执行本函数末尾的 return：它首次被调度时从复制的现场恢复，
// copy_thread 已把该现场的 a0 设置为 0，因此普通 fork 的子进程看到返回值 0。
//
// 例：PID 为 2 的用户进程调用 fork，假设分配到的新 PID 是 3：
// sys_fork 传入 0、父进程的用户栈指针和保存的现场；新进程的 parent 指向 PID 2，
// pid 为 3。父进程沿系统调用返回得到 3；子进程以后被调度并恢复现场时得到 0。
// 这里的 PID 3 只是示例，实际编号由 get_pid 根据已有进程分配。
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    // ===== 1. 检查数量并创建子进程的管理信息 =====
    // nr_process 是当前记录的进程总数；达到上限时尚未分配资源，直接报告失败。
    if (nr_process >= MAX_PROCESS) return -E_NO_FREE_PROC;
    // alloc_proc 从内核堆分配并初始化进程控制块（PCB），供后续各步骤填写。
    // 此时 proc 还没有加入全局进程表，调度器也不会把它作为可运行进程选择。
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL) return -E_NO_MEM;
    // 先记下创建者；后面的 set_links 再把子进程接入父子关系链。
    proc->parent = current;
    // ===== 2. 为子进程准备内核栈 =====
    // 该栈供子进程将来执行内核代码和保存异常现场使用，与用户栈不是同一块。
    // 若分配失败，只有 PCB 已分配，因此释放 PCB 后返回内存不足。
    if (setup_kstack(proc) != 0) {
        kfree(proc);
        return -E_NO_MEM;
    }
    // ===== 3. 准备子进程的用户地址空间 =====
    // copy_mm 根据 clone_flags 决定共享还是复制当前进程已有的用户地址空间；
    // 普通 fork 的复制路径继续调用 vmm.c 的 dup_mmap 和 pmm.c 的 copy_range。
    // 若当前进程没有用户 mm（例如纯内核线程），copy_mm 直接返回，不复制用户页。
    int ret = copy_mm(clone_flags, proc);
    // copy_mm 负责清理它创建失败的地址空间；这里再释放已建好的内核栈和 PCB，
    // 将原错误码交还调用方，避免把尚未完成的子进程发布到全局进程表。
    if (ret != 0) {
        put_kstack(proc);
        kfree(proc);
        return ret;
    }
    // ===== 4. 准备子进程第一次运行时恢复的现场 =====
    // copy_thread 把 tf 复制到子进程的内核栈，设置子进程的栈指针和 a0=0，
    // 并让首次上下文切换进入 forkret；forkret 随后走 trap 返回路径恢复现场。
    copy_thread(proc, stack, tf);
    // ===== 5. 分配 PID 并登记到进程管理结构 =====
    // 先保存并关闭本 CPU 的中断，避免本地中断在这些关联操作中途打断；
    // intr_flag 记录原来的中断状态，结束时按原状态恢复，而非一律开启中断。
    bool intr_flag;
    local_intr_save(intr_flag);
    // get_pid 在已有进程编号中寻找可用值，作为父进程之后能识别子进程的编号。
    proc->pid = get_pid();
    // PID 哈希表供 find_proc 等按编号查找；进程链表和父子关系供调度、等待使用。
    hash_proc(proc);
    // set_links 还会增加 nr_process；这些登记必须在子进程变为可运行之前完成。
    set_links(proc);
    local_intr_restore(intr_flag);
    // ===== 6. 允许调度，并向当前调用方报告结果 =====
    // wakeup_proc 将子进程设为 PROC_RUNNABLE；它只是允许以后被选择，
    // 不保证子进程立刻运行，也不保证父子进程的后续执行顺序。
    wakeup_proc(proc);
    // 用户 fork 路径中，此值经 syscall 写回父进程的返回寄存器；子进程的 0
    // 来自第 4 步设置的独立现场，而不是这条 return 执行了两次。
    return proc->pid;
}


//lab5 function4 2413140 颜国庄（负责人）
// 结束 current 并记录 error_code，供父进程 do_wait 读取；成功后不返回。
// 例：子进程 exit(42) 后成为僵尸并保存 42，父 waitpid 再取得 42 并回收 PCB。
// 当前仍在使用自己的内核栈，所以栈和 PCB 最终由父进程回收。
int do_exit(int error_code)
{
    if (current == idleproc || current == initproc) panic("protected process cannot exit");
    // ===== 1. 离开用户页表，按 mm 引用计数回收地址空间 =====
    // 切换到启动页表后再销毁旧 mm，避免继续使用即将释放的页表。
    struct mm_struct *mm = current->mm;
    if (mm != NULL) {
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
        write_csr(satp, 0x8000000000000000ULL | (boot_pgdir_pa >> RISCV_PGSHIFT));
        flush_tlb();
        if (mm_count_dec(mm) == 0) {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
    }
    // ===== 2. 标记退出、唤醒父进程，并把尚存子进程交给 initproc =====
    bool intr_flag;
    local_intr_save(intr_flag);
    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;
    if (current->parent->wait_state == WT_CHILD) wakeup_proc(current->parent);
    // 每次摘下孩子链表头并插到 initproc 的孩子链表头；僵尸孩子也需唤醒等待者。
    while (current->cptr != NULL) {
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        if (child->optr != NULL) child->optr->yptr = NULL;
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL) child->optr->yptr = child;
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE && initproc->wait_state == WT_CHILD)
            wakeup_proc(initproc);
    }
    local_intr_restore(intr_flag);
    // ===== 3. 切离僵尸进程；父进程稍后在 do_wait 释放 PCB 和内核栈 =====
    schedule();
    panic("zombie process resumed");
}

//lab5 function4 2413140 颜国庄（负责人）
// yield 的内核入口：设置重新调度请求并返回 0，实际切换在返回路径中进行。
int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

//lab5 function4 2413140 颜国庄（负责人）
// 请求 PID 对应的进程退出：无效 PID、init 或重复请求返回 -E_INVAL。
// 这里只设置退出标记而不直接释放目标；若目标在可中断等待，则唤醒它处理退出。
int do_kill(int pid)
{
    struct proc_struct *proc = find_proc(pid);
    if (proc == NULL || proc == initproc || proc->flags & PF_EXITING) return -E_INVAL;
    bool intr_flag;
    local_intr_save(intr_flag);
    proc->flags |= PF_EXITING;
    if (proc->wait_state & WT_INTERRUPTED) wakeup_proc(proc);
    local_intr_restore(intr_flag);
    return 0;
}

//lab5 function2 2413905 马诗渊（负责人）
// 等待当前进程的子进程：pid>0 等指定孩子，pid=0 等任意孩子；pid<0 返回错误。
// code_store 非 NULL 时接收退出码，须位于当前用户地址空间的可写范围。
// 例：waitpid(3,&code) 在孩子 3 尚未退出时睡眠；它 exit(42) 后父进程被唤醒，
// 本函数写入 code=42，摘除并释放子 PCB/内核栈，再返回 0。
int do_wait(int pid, int *code_store)
{
    // ===== 1. 校验参数，避免将退出码写入不允许的地址 =====
    if (pid < 0) return -E_BAD_PROC;
    if (code_store != NULL && !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(int), 1))
        return -E_INVAL;
    // ===== 2. 在临界区查找指定或任意孩子 =====
    // 被唤醒后重新查找：唤醒只代表条件可能改变，不保证目标已可回收。
    for (;;) {
        bool intr_flag, found = 0;
        struct proc_struct *proc = NULL;
        local_intr_save(intr_flag);
        if (pid != 0) {
            proc = find_proc(pid);
            if (proc != NULL && proc->parent == current) found = 1;
            else proc = NULL;
        } else {
            for (struct proc_struct *p = current->cptr; p != NULL; p = p->optr) {
                found = 1;
                if (p->state == PROC_ZOMBIE) { proc = p; break; }
            }
        }
        // 没有匹配的子进程时不能无限等待，恢复中断状态后报告错误。
        if (!found) {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }
        // ===== 3. 在保护区内取得退出码并摘链，再释放不再使用的内核资源 =====
        if (proc != NULL && proc->state == PROC_ZOMBIE) {
            if (code_store != NULL) *code_store = proc->exit_code;
            unhash_proc(proc);
            remove_links(proc);
            local_intr_restore(intr_flag);
            put_kstack(proc);
            kfree(proc);
            return 0;
        }
        // ===== 4. 孩子存在但未退出：登记等待状态，切换到其他可运行进程 =====
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        local_intr_restore(intr_flag);
        schedule();
        // 睡眠期间可能被 kill 唤醒，此时先执行退出，不能继续等待。
        if (current->flags & PF_EXITING) do_exit(-E_KILLED);
    }
}

//lab5 function2 2413905 马诗渊（负责人）
// Construct a complete user address space while it is still inactive.
// 从 binary 指向的 size 字节 ELF 映像创建当前进程的新用户地址空间。
// do_execve 调用它；成功返回 0 并设置 current 的页表和现场，失败返回错误。
// 例：一个段 filesz=100、memsz=200：先分配并清零页面，再拷入 100 字节，
// 余下的 100 字节保持为零；段权限、用户栈和入口之后供用户程序执行。
static int load_icode(unsigned char *binary, size_t size)
{
    // ===== 1. 校验 ELF 头和程序头表范围，再创建尚未启用的 mm/页表 =====
    if (size < sizeof(struct elfhdr)) return -E_INVAL_ELF;
    struct elfhdr *elf = (struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC || elf->e_phentsize != sizeof(struct proghdr) ||
        elf->e_phoff > size || elf->e_phnum > (size - elf->e_phoff) / sizeof(struct proghdr))
        return -E_INVAL_ELF;
    struct mm_struct *mm = mm_create();
    if (mm == NULL) return -E_NO_MEM;
    if (setup_pgdir(mm) != 0) { mm_destroy(mm); return -E_NO_MEM; }
    int ret = -E_INVAL_ELF;
    // ===== 2. 按 ELF 的可加载段建立区域、分配页面并复制文件内容 =====
    // 边界判断使用减法检查，避免 offset 和 size 先相加导致整数溢出。
    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);
    for (int i = 0; i < elf->e_phnum; i++, ph++) {
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
            ph->p_filesz > size - ph->p_offset || ph->p_va < USERBASE ||
            ph->p_va >= USERTOP || ph->p_memsz > USERTOP - ph->p_va) goto fail;
        // vm_flags 描述区域合法权限；perm 写入叶子页表项，供硬件检查。
        uint32_t vm_flags = 0, perm = PTE_U;
        if (ph->p_flags & ELF_PF_R) { vm_flags |= VM_READ; perm |= PTE_R; }
        if (ph->p_flags & ELF_PF_W) { vm_flags |= VM_WRITE; perm |= PTE_R | PTE_W; }
        if (ph->p_flags & ELF_PF_X) { vm_flags |= VM_EXEC; perm |= PTE_X; }
        ret = mm_map(mm, ph->p_va, ph->p_memsz, vm_flags, NULL);
        if (ret != 0) goto fail;
        // 页面先清零：未初始化部分保持为零，也不会暴露之前使用者的数据。
        uintptr_t end = ph->p_va + ph->p_memsz;
        for (uintptr_t va = ROUNDDOWN(ph->p_va, PGSIZE); va < end; va += PGSIZE) {
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            if (page == NULL) { ret = -E_NO_MEM; goto fail; }
            memset(page2kva(page), 0, PGSIZE);
        }
        // 每次最多复制到当前页末尾；跨页后查找下一页，直到 filesz 字节全部复制。
        size_t copied = 0;
        while (copied < ph->p_filesz) {
            uintptr_t va = ph->p_va + copied;
            size_t n = PGSIZE - PGOFF(va);
            if (n > ph->p_filesz - copied) n = ph->p_filesz - copied;
            pte_t *pte = get_pte(mm->pgdir, va, 0);
            memcpy((char *)page2kva(pte2page(*pte)) + PGOFF(va), binary + ph->p_offset + copied, n);
            copied += n;
        }
    }
    // ===== 3. 建立用户栈：最低页保留作保护页，其余页面分配并清零 =====
    ret = mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE, VM_READ | VM_WRITE | VM_STACK, NULL);
    if (ret != 0) goto fail;
    for (uintptr_t va = USTACKTOP - USTACKSIZE + PGSIZE; va < USTACKTOP; va += PGSIZE) {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, PTE_U | PTE_R | PTE_W);
        if (page == NULL) { ret = -E_NO_MEM; goto fail; }
        memset(page2kva(page), 0, PGSIZE);
    }
    // ===== 4. 启用新地址空间，构造从 ELF 入口进入用户态的 trapframe =====
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    write_csr(satp, 0x8000000000000000ULL | (current->pgdir >> RISCV_PGSHIFT));
    flush_tlb();
    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(*tf));
    // 用户栈向低地址增长；epc 是入口，SPP 清零使 sret 返回用户态。
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf->e_entry;
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE) & ~(SSTATUS_SPP | SSTATUS_SIE);
    return 0;
fail:
    // 装载失败时 mm 尚未交给当前进程，依次释放其区域、页表和管理结构。
    exit_mmap(mm);
    put_pgdir(mm);
    mm_destroy(mm);
    return ret;
}

//lab5 function2 2413905 马诗渊（负责人）
// 用 binary/size 指定的 ELF 替换当前进程映像，name/len 给出新名称。
// 启动路径的 oldmm 为 NULL；用户 exec 先检查并暂存映像，因为旧地址空间一旦
// 释放，binary 原指针就不可继续使用。装载失败时可能退出当前进程。
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    // ===== 1. 在旧地址空间仍有效时取得名称和可执行文件 =====
    struct mm_struct *oldmm = current->mm;
    char local_name[PROC_NAME_LEN + 1];
    if (len > PROC_NAME_LEN) len = PROC_NAME_LEN;
    memset(local_name, 0, sizeof(local_name));
    if (len && !copy_from_user(oldmm, local_name, name, len, 0)) return -E_INVAL;
    unsigned char *image = binary;
    if (oldmm != NULL) {
        if (size == 0 || size > (PGSIZE << KMALLOC_MAX_ORDER) ||
            !user_mem_check(oldmm, (uintptr_t)binary, size, 0)) return -E_INVAL;
        image = kmalloc(size);
        if (image == NULL) return -E_NO_MEM;
        memcpy(image, binary, size);
        // ===== 2. 切回内核页表，按引用计数释放旧地址空间 =====
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
        write_csr(satp, 0x8000000000000000ULL | (boot_pgdir_pa >> RISCV_PGSHIFT));
        flush_tlb();
        if (mm_count_dec(oldmm) == 0) {
            exit_mmap(oldmm);
            put_pgdir(oldmm);
            mm_destroy(oldmm);
        }
    }
    // ===== 3. 装载新映像并释放临时副本；装载失败则结束当前进程 =====
    int ret = load_icode(image, size);
    if (oldmm != NULL) kfree(image);
    if (ret != 0) do_exit(ret);
    set_proc_name(current, local_name);
    return 0;
}

//lab5 function2 2413905 马诗渊（负责人）
// 首个用户程序的内核启动入口：准备好新现场后通过 forkrets 进入用户态。
// 只有失败才返回错误码；成功后控制流不再回到这条内核线程路径。
static int kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret == 0) {
        forkrets(current->tf);
        __builtin_unreachable();
    }
    return ret;
}


// 宏把链接进内核镜像的用户 ELF 起始符号与大小传给 kernel_execve；
// TEST 构建选择指定程序，未定义 TEST 时 user_main 默认选择 hello。
#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


//lab5 function2 2413905 马诗渊（负责人）
// init_main 创建的过渡内核线程入口：选择内嵌用户程序并交给 kernel_execve。
static int user_main(void *arg)
{
#ifdef TEST
    return KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    return KERNEL_EXECVE(hello);
#endif
}

//lab5 function2 2413905 马诗渊（负责人）
// initproc 入口：启动 user_main，等待并回收子进程，检查空闲页和堆使用量。
// 实验中的用户进程全部退出后，本线程睡眠并交出 CPU。
static int init_main(void *arg)
{
    size_t free_and_arena = nr_free_pages() + kmalloc_reserved_pages();
    size_t heap_bytes = kallocated();
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0) panic("create user_main failed");
    while (do_wait(0, NULL) == 0) { }
    assert(current->cptr == NULL && nr_process == 2);
    assert(nr_free_pages() + kmalloc_reserved_pages() == free_and_arena);
    assert(kallocated() == heap_bytes);
    cprintf("all user-mode processes have quit.\n");
    cprintf("init check memory pass.\n");
    for (;;) {
        current->state = PROC_SLEEPING;
        schedule();
    }
}

// 内核初始化时建立进程链表、PID 哈希表、idleproc 和 initproc。
// 例：idle 的 PID 固定为 0；kernel_thread 创建 init 后，调度器才可切换到它。
void proc_init(void)
{
    list_init(&proc_list);
    for (int i = 0; i < HASH_LIST_SIZE; i++) list_init(&hash_list[i]);
    idleproc = alloc_proc();
    if (idleproc == NULL) panic("cannot allocate idle process");
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;
    int pid = kernel_thread(init_main, NULL, 0);
    if (pid <= 0 || (initproc = find_proc(pid)) == NULL) panic("cannot create init process");
    set_proc_name(initproc, "init");
}



