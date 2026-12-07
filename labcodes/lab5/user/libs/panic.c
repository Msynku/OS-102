// 文件导读：用户态断言失败与警告输出；ulib.h 的 panic/warn 宏传入文件和行号。
// 用户 panic 最终调用 exit，交给内核结束进程；不要与内核 panic 混淆。
#include <defs.h>
#include <stdarg.h>
#include <stdio.h>
#include <ulib.h>
#include <error.h>

// 输出文件、行号和格式化消息，再以 -E_PANIC 退出当前用户进程。
void
__panic(const char *file, int line, const char *fmt, ...) {
    // print the 'message'
    va_list ap;
    va_start(ap, fmt);
    cprintf("user panic at %s:%d:\n    ", file, line);
    vcprintf(fmt, ap);
    cprintf("\n");
    va_end(ap);
    exit(-E_PANIC);
}

// 打印用户警告但不退出；参数布局与 __panic 相同。
void
__warn(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    cprintf("user warning at %s:%d:\n    ", file, line);
    vcprintf(fmt, ap);
    cprintf("\n");
    va_end(ap);
}

