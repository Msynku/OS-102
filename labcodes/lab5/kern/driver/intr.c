// 文件导读：S 态全局中断开关，sync.h 用它保存/恢复临界区的原中断状态。
#include <intr.h>
#include <riscv.h>

/* intr_enable - enable irq interrupt */
// 设置 sstatus.SIE，允许 S 态全局中断；不单独配置各中断来源。
void intr_enable(void) { set_csr(sstatus, SSTATUS_SIE); }

/* intr_disable - disable irq interrupt */
// 清除 sstatus.SIE，暂时关闭当前 CPU 的 S 态全局中断。
void intr_disable(void) { clear_csr(sstatus, SSTATUS_SIE); }
