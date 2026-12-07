// 文件导读：用户程序公共入口。从 initcode.S 的 _start 进入，先调用用户 main，
// 再把 main 的返回值交给 exit；因此 main 返回后仍会通过内核完成进程退出。
#include <ulib.h>

int main(void);

// 例：hello 的 main 返回 0，umain 随即调用 exit(0)，不再返回到 _start。
void
umain(void) {
    int ret = main();
    exit(ret);
}

