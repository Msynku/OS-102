// 文件导读：用户侧系统调用 ABI。ulib.c 将易用接口转为 sys_*，本文件把编号和
// 参数放入寄存器并执行 ecall；内核的 trap.c 和 syscall.c 接收、分发和返回结果。
// 建议先读 syscall，再对照 sys_fork、sys_wait 和内核分发表。
#include <defs.h>
#include <unistd.h>
#include <stdarg.h>
#include <syscall.h>

// 所有 sys_* 共用的入口：num 为调用号，arg0~arg4 为最多五个机器字参数，
// 返回内核写回的 a0。例：sys_wait(pid,store) 分别把 pid 和指针放在 a1、a2。
// ecall 使当前进程从 U 态进入内核；完成后从下一条指令继续，取回 a0。
static inline int
syscall(int64_t num, uintptr_t arg0, uintptr_t arg1, uintptr_t arg2,
        uintptr_t arg3, uintptr_t arg4) {
    // ===== 1. 遵循本实验约定：a0 放编号，a1~a5 放参数 =====
    register uintptr_t a0 asm("a0") = num;
    register uintptr_t a1 asm("a1") = arg0;
    register uintptr_t a2 asm("a2") = arg1;
    register uintptr_t a3 asm("a3") = arg2;
    register uintptr_t a4 asm("a4") = arg3;
    register uintptr_t a5 asm("a5") = arg4;
    // ===== 2. 发起请求；a0 是输入也是输出，memory 告知编译器内存可能改变 =====
    asm volatile ("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5) : "memory");
    return (int)a0;
}

// 以下封装只负责选择编号和排列参数；指针合法性由内核处理，不在这里判断。
int
sys_exit(int64_t error_code) {
    return syscall(SYS_exit, error_code, 0, 0, 0, 0);
}

int
sys_fork(void) {
    return syscall(SYS_fork, 0, 0, 0, 0, 0);
}

// pid 为 0 表示等待任意孩子；store 可为 NULL，非 NULL 时接收退出码。
int
sys_wait(int64_t pid, int *store) {
    return syscall(SYS_wait, pid, (uintptr_t)store, 0, 0, 0);
}

// name/len 与 binary/size 一起传给内核；binary 是 ELF 字节而不是文件路径。
int
sys_exec(const char *name, size_t len, const unsigned char *binary, size_t size) {
    return syscall(SYS_exec, (uintptr_t)name, len, (uintptr_t)binary, size, 0);
}

int
sys_yield(void) {
    return syscall(SYS_yield, 0, 0, 0, 0, 0);
}

int
sys_kill(int64_t pid) {
    return syscall(SYS_kill, pid, 0, 0, 0, 0);
}

int
sys_getpid(void) {
    return syscall(SYS_getpid, 0, 0, 0, 0, 0);
}

int
sys_putc(int64_t c) {
    return syscall(SYS_putc, c, 0, 0, 0, 0);
}

int
sys_pgdir(void) {
    return syscall(SYS_pgdir, 0, 0, 0, 0, 0);
}

