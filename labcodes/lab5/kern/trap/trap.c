// 文件导读：Trap 的 C 侧处理。trapentry.S 先保存寄存器，再调用这里的 trap；
// 本文件区分中断和异常，将用户 ecall 交给 syscall.c，并在返回用户态前处理
// 退出或调度请求。推荐顺序：idt_init → trap → trap_dispatch → exception_handler。
#include <defs.h>
#include <mmu.h>
#include <memlayout.h>
#include <clock.h>
#include <trap.h>
#include <riscv.h>
#include <stdio.h>
#include <assert.h>
#include <console.h>
#include <vmm.h>
#include <kdebug.h>
#include <unistd.h>
#include <syscall.h>
#include <error.h>
#include <sched.h>
#include <sync.h>
#include <sbi.h>

#define TICK_NUM 100

// 时钟达到打印间隔时输出计数；评分构建还用这一位置结束测试。
static void print_ticks()
{
    cprintf("%d ticks\n", TICK_NUM);
#ifdef DEBUG_GRADE
    cprintf("End of Test.\n");
    panic("EOT: kernel seems ok.");
#endif
}

/* idt_init - initialize IDT to each of the entry points in kern/trap/vectors.S */
// 内核启动时设置 stvec 指向 __alltraps；sscratch=0 约定当前处于内核栈，
// SUM 允许内核按本实验实现访问用户页。此函数设置入口，不直接处理某次异常。
void idt_init(void)
{
    extern void __alltraps(void);
    /* Set sscratch register to 0, indicating to exception vector that we are
     * presently executing in the kernel */
    write_csr(sscratch, 0);
    /* Set the exception vector address */
    write_csr(stvec, &__alltraps);
    /* Allow kernel to access user memory */
    set_csr(sstatus, SSTATUS_SUM);
}

/* trap_in_kernel - test if trap happened in kernel */
// 检查保存的 SPP：1 表示 trap 前在 S 态，0 表示来自 U 态。
bool trap_in_kernel(struct trapframe *tf)
{
    return (tf->status & SSTATUS_SPP) != 0;
}

// 诊断未处理事件：打印保存的通用寄存器、返回地址和原因，不修改现场。
void print_trapframe(struct trapframe *tf)
{
    cprintf("trapframe at %p\n", tf);
    // cprintf("trapframe at 0x%x\n", tf);
    print_regs(&tf->gpr);
    cprintf("  status   0x%08x\n", tf->status);
    cprintf("  epc      0x%08x\n", tf->epc);
    cprintf("  tval 0x%08x\n", tf->tval);
    cprintf("  cause    0x%08x\n", tf->cause);
}

// 按寄存器名打印 trapframe 内的通用寄存器，供 print_trapframe 定位问题。
void print_regs(struct pushregs *gpr)
{
    cprintf("  zero     0x%08x\n", gpr->zero);
    cprintf("  ra       0x%08x\n", gpr->ra);
    cprintf("  sp       0x%08x\n", gpr->sp);
    cprintf("  gp       0x%08x\n", gpr->gp);
    cprintf("  tp       0x%08x\n", gpr->tp);
    cprintf("  t0       0x%08x\n", gpr->t0);
    cprintf("  t1       0x%08x\n", gpr->t1);
    cprintf("  t2       0x%08x\n", gpr->t2);
    cprintf("  s0       0x%08x\n", gpr->s0);
    cprintf("  s1       0x%08x\n", gpr->s1);
    cprintf("  a0       0x%08x\n", gpr->a0);
    cprintf("  a1       0x%08x\n", gpr->a1);
    cprintf("  a2       0x%08x\n", gpr->a2);
    cprintf("  a3       0x%08x\n", gpr->a3);
    cprintf("  a4       0x%08x\n", gpr->a4);
    cprintf("  a5       0x%08x\n", gpr->a5);
    cprintf("  a6       0x%08x\n", gpr->a6);
    cprintf("  a7       0x%08x\n", gpr->a7);
    cprintf("  s2       0x%08x\n", gpr->s2);
    cprintf("  s3       0x%08x\n", gpr->s3);
    cprintf("  s4       0x%08x\n", gpr->s4);
    cprintf("  s5       0x%08x\n", gpr->s5);
    cprintf("  s6       0x%08x\n", gpr->s6);
    cprintf("  s7       0x%08x\n", gpr->s7);
    cprintf("  s8       0x%08x\n", gpr->s8);
    cprintf("  s9       0x%08x\n", gpr->s9);
    cprintf("  s10      0x%08x\n", gpr->s10);
    cprintf("  s11      0x%08x\n", gpr->s11);
    cprintf("  t3       0x%08x\n", gpr->t3);
    cprintf("  t4       0x%08x\n", gpr->t4);
    cprintf("  t5       0x%08x\n", gpr->t5);
    cprintf("  t6       0x%08x\n", gpr->t6);
}

extern struct mm_struct *check_mm_struct;

//lab3 时钟中断处理，并为用户态增加调度请求。
// scause 最高位标识中断；去掉该位得到原因号。定时中断重设下一次时钟，
// 给当前进程设置 need_resched，并每 TICK_NUM 次打印；其他中断打印现场。
// 例：第 100 次时钟会打印一次，实际进程切换在适当的 trap 返回路径中进行。
void interrupt_handler(struct trapframe *tf)
{
    uintptr_t cause = tf->cause & ~((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1));
    switch (cause) {
    case IRQ_S_TIMER:
        clock_set_next_event();
        if (current != NULL) current->need_resched = 1;
        if (++ticks % TICK_NUM == 0) print_ticks();
        break;
    default:
        print_trapframe(tf);
        break;
    }
}

//lab5 function1 2413140 颜国庄（负责人） update exception_handler
// 处理同步异常。用户 ecall 的返回地址前移 4，再交 syscall 分发；
// 其他异常打印现场：来自用户态则终止该进程，来自内核则 panic。
// 例：ecall 地址 0x1000 被处理后，返回地址设为 0x1004，避免重复调用。
void exception_handler(struct trapframe *tf)
{
    // ===== 1. 识别用户系统调用并准备返回下一条指令 =====
    if (tf->cause == CAUSE_USER_ECALL) {
        tf->epc += 4;
        syscall();
        return;
    }
    // ===== 2. 对未处理异常按来源处理：用户进程退出，内核异常终止系统 =====
    print_trapframe(tf);
    if (current != NULL && !trap_in_kernel(tf)) {
        do_exit(-E_KILLED);
    }
    panic("unhandled kernel exception %lx at %lx", tf->cause, tf->epc);
}


// 按原因寄存器最高位分发：最高位 1 是中断，0 是同步异常。
static inline void trap_dispatch(struct trapframe *tf)
{
    if ((intptr_t)tf->cause < 0)
    {
        // interrupts
        interrupt_handler(tf);
    }
    else
    {
        // exceptions
        exception_handler(tf);
    }
}

/* *
 * trap - handles or dispatches an exception/interrupt. if and when trap() returns,
 * the code in kern/trap/trapentry.S restores the old CPU state saved in the
 * trapframe and then uses the iret instruction to return from the exception.
 * */
// 汇编入口调用的 C 总入口，tf 指向保存在当前内核栈的现场。
// 例：用户 getpid 的 ecall 经过 dispatch/exception_handler/syscall；
// 返回前恢复 current 原 tf，再按退出和调度标记决定是否继续该用户进程。
void trap(struct trapframe *tf)
{
    // dispatch based on what type of trap occurred
    //    cputs("some trap");
    if (current == NULL)
    {
        trap_dispatch(tf);
    }
    else
    {
        // ===== 1. 临时登记本次现场；嵌套异常返回后还要恢复之前的 tf =====
        struct trapframe *otf = current->tf;
        current->tf = tf;

        bool in_kernel = trap_in_kernel(tf);

        // ===== 2. 处理事件；只在准备回用户态时执行退出或调度检查 =====
        trap_dispatch(tf);

        current->tf = otf;
        if (!in_kernel)
        {
            if (current->flags & PF_EXITING)
            {
                do_exit(-E_KILLED);
            }
            if (current->need_resched)
            {
                schedule();
            }
        }
    }
}
