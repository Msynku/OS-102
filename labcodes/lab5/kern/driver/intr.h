// 文件导读：S 态全局中断开关声明，sync.h 和初始化流程使用。
#ifndef __KERN_DRIVER_INTR_H__
#define __KERN_DRIVER_INTR_H__

void intr_enable(void);
void intr_disable(void);

#endif /* !__KERN_DRIVER_INTR_H__ */

