// 文件导读：历史中断控制器接口声明；本实验 picirq.c 的函数为占位空实现。
#ifndef __KERN_DRIVER_PICIRQ_H__
#define __KERN_DRIVER_PICIRQ_H__

void pic_init(void);
void pic_enable(unsigned int irq);

#endif /* !__KERN_DRIVER_PICIRQ_H__ */

