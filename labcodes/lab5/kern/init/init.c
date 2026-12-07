// 文件导读：内核 C 语言初始化主线，从 entry.S 的 kern_entry 跳入。
// 初始化内存、Trap、进程、时钟后进入 idle；阅读时对照各模块的 init 函数。
#include <defs.h>
#include <stdio.h>
#include <string.h>
#include <console.h>
#include <kdebug.h>
#include <picirq.h>
#include <trap.h>
#include <clock.h>
#include <intr.h>
#include <pmm.h>
#include <vmm.h>
#include <proc.h>
#include <kmonitor.h>
#include <dtb.h>

int kern_init(void) __attribute__((noreturn));
void grade_backtrace(void);

// 清理 BSS 后依次准备设备与内核子系统；此入口不返回。
int kern_init(void)
{
    // ===== 1. 清零未初始化全局数据，准备设备树和控制台 =====
    extern char edata[], end[];
    memset(edata, 0, end - edata);
    dtb_init();
    cons_init(); // init the console

    const char *message = "(THU.CST) os is loading ...";
    cprintf("%s\n\n", message);

    print_kerninfo();

    // grade_backtrace();

    // ===== 2. 先准备物理内存与 Trap，再初始化虚拟内存和进程管理 =====
    pmm_init(); // init physical memory management

    pic_init(); // init interrupt controller
    idt_init(); // init interrupt descriptor table

    vmm_init();  // init virtual memory management
    proc_init(); // init process table

    // ===== 3. 准备并开启时钟中断，进入 idle 等待调度 =====
    clock_init();  // init clock interrupt
    intr_enable(); // enable irq interrupt

    cpu_idle(); // run idle process
}

// 早期实验保留的局部状态示例；当前 kern_init 没有调用它。
static void
lab1_print_cur_status(void)
{
    static int round = 0;
    round++;
}
