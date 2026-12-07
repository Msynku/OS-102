// 文件导读：内核侧系统调用分发。用户库经 ecall 进入 trap.c，trap 将保存的
// trapframe 交给本文件读取编号和参数；sys_* 再调用 proc.c、pmm.c 等实际实现。
// 先读 syscall 和 syscalls 表，再结合 user/libs/syscall.c 对照两侧寄存器约定。
#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>
#include <error.h>

//lab5 function1 2413140 颜国庄（负责人）
// 以下小封装把统一的机器字参数转换为具体类型；退出、等待和地址合法性等
// 语义由 do_* 负责。普通 fork 使用 0 标志、当前保存的用户 sp 和 trapframe。
static int sys_exit(uint64_t arg[]) { return do_exit((int)arg[0]); }
static int sys_fork(uint64_t arg[])
{
    return do_fork(0, current->tf->gpr.sp, current->tf);
}
static int sys_wait(uint64_t arg[]) { return do_wait((int)arg[0], (int *)(uintptr_t)arg[1]); }
static int sys_exec(uint64_t arg[])
{
    return do_execve((const char *)(uintptr_t)arg[0], (size_t)arg[1],
                     (unsigned char *)(uintptr_t)arg[2], (size_t)arg[3]);
}
static int sys_yield(uint64_t arg[]) { return do_yield(); }
static int sys_kill(uint64_t arg[]) { return do_kill((int)arg[0]); }
static int sys_getpid(uint64_t arg[]) { return current->pid; }
static int sys_putc(uint64_t arg[]) { cputchar((int)arg[0]); return 0; }
static int sys_pgdir(uint64_t arg[]) { print_pgdir(); return 0; }

// 下标是 libs/unistd.h 中的系统调用号，条目是相应处理函数；空槽不可调用。
static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_pgdir]             sys_pgdir,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

//lab5 function1 2413140 颜国庄（负责人）
// 处理当前进程一次用户态系统调用。输入是 current->tf 中保存的 a0~a5；
// a0 最初是编号，a1~a5 是参数；处理后把返回值写回同一现场的 a0。
// 例：getpid 的编号为 SYS_getpid，无参数，经表找到 sys_getpid，返回当前 PID。
// 不存在的编号或空表项返回 -E_INVAL，而不是越界调用随机地址。
void syscall(void)
{
    // ===== 1. 从 trap 保存的现场取得编号和五个机器字参数 =====
    struct trapframe *tf = current->tf;
    uintptr_t num = tf->gpr.a0;
    uint64_t args[5] = {tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5};
    // ===== 2. 检查边界并分发，最后把结果交给恢复用户态的路径 =====
    int ret = -E_INVAL;
    if (num < NUM_SYSCALLS && syscalls[num] != NULL) ret = syscalls[num](args);
    tf->gpr.a0 = (intptr_t)ret;
}
