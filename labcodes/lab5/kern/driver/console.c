// 文件导读：内核控制台的 SBI 适配；kern/libs/stdio.c 调用这里输出字符，
// 用户输出则先经 sys_putc 进入内核。此版本的设备初始化/中断回调为空实现。
#include <sbi.h>
#include <sync.h>
#include <defs.h>
#include <console.h>

/* kbd_intr - try to feed input characters from keyboard */
// 当前版本未实现键盘中断处理。
void kbd_intr(void) {}

/* serial_intr - try to feed input characters from serial port */
// 当前版本未实现串口中断处理。
void serial_intr(void) {}

/* cons_init - initializes the console devices */
// 当前版本依赖 SBI 控制台，此初始化函数为空。
void cons_init(void) {}

/* cons_putc - print a single character @c to console devices */
// 本地中断保护下通过 SBI 输出字符 c，随后恢复原中断状态。
void cons_putc(int c) {
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        sbi_console_putchar((unsigned char)c);
    }
    local_intr_restore(intr_flag);
}

/* *
 * cons_getc - return the next input character from console,
 * or 0 if none waiting.
 * */
// 返回 SBI 读字符的原始结果；此函数本身不将无输入状态统一转换为 0。
int cons_getc(void) {
    int c = 0;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        c = sbi_console_getchar();
    }
    local_intr_restore(intr_flag);
    return c;
}
