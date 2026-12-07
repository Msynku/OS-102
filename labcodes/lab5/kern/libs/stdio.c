// 文件导读：内核态格式化输出，vprintfmt 逐字符回调 cons_putc/SBI。
// 与 user/libs/stdio.c 的同名接口区分：用户侧要经系统调用才能输出。
#include <defs.h>
#include <stdio.h>
#include <console.h>

/* HIGH level console I/O */

/* *
 * cputch - writes a single character @c to stdout, and it will
 * increace the value of counter pointed by @cnt.
 * */
// 格式化器的单字符回调，输出 c 并累加调用者提供的计数。
static void
cputch(int c, int *cnt)
{
    cons_putc(c);
    (*cnt)++;
}

/* *
 * vcprintf - format a string and writes it to stdout
 *
 * The return value is the number of characters which would be
 * written to stdout.
 *
 * Call this function if you are already dealing with a va_list.
 * Or you probably want cprintf() instead.
 * */
// 根据 fmt 和已有参数列表输出，返回发送字符数。
int vcprintf(const char *fmt, va_list ap)
{
    int cnt = 0;
    vprintfmt((void *)cputch, &cnt, fmt, ap);
    return cnt;
}

/* *
 * cprintf - formats a string and writes it to stdout
 *
 * The return value is the number of characters which would be
 * written to stdout.
 * */
// 包装可变参数后交 vcprintf，供内核打印状态和错误。
int cprintf(const char *fmt, ...)
{
    va_list ap;
    int cnt;
    va_start(ap, fmt);
    cnt = vcprintf(fmt, ap);
    va_end(ap);
    return cnt;
}

/* cputchar - writes a single character to stdout */
// 输出一个字符，系统调用 sys_putc 使用此入口。
void cputchar(int c)
{
    cons_putc(c);
}

/* *
 * cputs- writes the string pointed by @str to stdout and
 * appends a newline character.
 * */
// 顺序输出零结尾字符串并追加换行，返回字符总数。
int cputs(const char *str)
{
    int cnt = 0;
    char c;
    while ((c = *str++) != '\0')
    {
        cputch(c, &cnt);
    }
    cputch('\n', &cnt);
    return cnt;
}

/* getchar - reads a single non-zero character from stdin */
// 不断向控制台取输入，直到得到非零字符后返回；当前实现是忙等待。
int getchar(void)
{
    int c;
    while ((c = cons_getc()) == 0)
        /* do nothing */;
    return c;
}
