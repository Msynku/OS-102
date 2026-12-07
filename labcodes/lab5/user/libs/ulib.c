// 文件导读：提供用户程序调用的 fork、exec、wait 等 C 接口。
// 本层把参数交给 user/libs/syscall.c；实际进程和内存操作由内核完成。
// 阅读顺序：fork/waitpid/exit → syscall.c → kern/syscall/syscall.c → proc.c。
#include <defs.h>
#include <syscall.h>
#include <stdio.h>
#include <ulib.h>
#include <string.h>

// 请求当前进程退出并携带 error_code；正常情况下 sys_exit 不返回。
// 若意外返回，打印错误并停在循环中，避免继续执行已应结束的程序。
void
exit(int error_code) {
    sys_exit(error_code);
    cprintf("BUG: exit failed.\n");
    while (1);
}

// 创建子进程：父侧得到子 PID，子侧得到 0，失败时得到负值。
int
fork(void) {
    return sys_fork();
}

// 用内存中的 ELF 二进制替换当前程序；成功后从新程序入口执行而非返回原位置。
int
exec(const char *name, const unsigned char *binary, size_t size) {
    return sys_exec(name, strlen(name), binary, size);
}

// 等待任意子进程，不接收退出码；无可等待的孩子时返回内核错误。
int
wait(void) {
    return sys_wait(0, NULL);
}

// 等待指定 pid，把退出码写入 store；返回值是等待操作的状态，不是退出码。
int
waitpid(int pid, int *store) {
    return sys_wait(pid, store);
}

// 提出重新调度请求；何时以及切换到谁由内核调度器决定。
void
yield(void) {
    sys_yield();
}

// 向 pid 对应进程发出退出请求，返回请求处理状态。
int
kill(int pid) {
    return sys_kill(pid);
}

// 请求内核返回当前进程的 PID。
int
getpid(void) {
    return sys_getpid();
}

//print_pgdir - print the PDT&PT
// 请求内核打印当前地址映射信息，供实验观察页表。
void
print_pgdir(void) {
    sys_pgdir();
}

