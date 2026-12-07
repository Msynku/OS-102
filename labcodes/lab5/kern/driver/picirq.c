// 文件导读：历史中断控制器接口占位；本实验实现均为空，不要误认为已配置 8259。
// 时钟中断由 clock.c、SBI 和 trap.c 的对应流程处理。
#include <picirq.h>

// 接受 irq 参数但当前不执行任何操作。
void pic_enable(unsigned int irq) {}

/* pic_init - initialize the 8259A interrupt controllers */
// init.c 调用此占位接口；当前没有实际初始化控制器。
void pic_init(void) {}
