// 文件导读：内核致命错误与警告输出；assert.h、trap.c 和内存管理调用这里。
// 本实现的 panic 打印后请求 SBI 关机；若固件返回，则关闭中断并进入监视器循环。
#include <defs.h>
#include <stdio.h>
#include <intr.h>
#include <kmonitor.h>
#include <sbi.h>

static bool is_panic = 0;

/* *
 * __panic - __panic is called on unresolvable fatal errors. it prints
 * "panic: 'message'", and then enters the kernel monitor.
 * */
// 防止重复 panic 再次打印；首次调用记录状态并输出位置/消息，此函数不正常返回。
void __panic(const char *file, int line, const char *fmt, ...)
{
    if (is_panic)
    {
        goto panic_dead;
    }
    is_panic = 1;

    // print the 'message'
    va_list ap;
    va_start(ap, fmt);
    cprintf("kernel panic at %s:%d:\n    ", file, line);
    vcprintf(fmt, ap);
    cprintf("\n");
    va_end(ap);

panic_dead:
    // No debug monitor here
    sbi_shutdown();
    intr_disable();
    while (1)
    {
        kmonitor(NULL);
    }
}

/* __warn - like panic, but don't */
// 打印警告并返回，不设置 panic 状态。
void __warn(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    cprintf("kernel warning at %s:%d:\n    ", file, line);
    vcprintf(fmt, ap);
    cprintf("\n");
    va_end(ap);
}

// 返回是否曾进入内核 panic，供调试监视器使用。
bool is_kernel_panic(void)
{
    return is_panic;
}
