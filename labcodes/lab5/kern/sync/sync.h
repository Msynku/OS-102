// 文件导读：本地中断保护与简单锁，供进程链表、页分配和 mm 复制使用。
// local_intr_save 保存原 SIE 状态并关闭中断，restore 只在原先开启时重新开启；
// 此机制保护本 CPU 上的临界区，不应单独当作完整的多核互斥方案。
#ifndef __KERN_SYNC_SYNC_H__
#define __KERN_SYNC_SYNC_H__

#include <defs.h>
#include <intr.h>
#include <sched.h>
#include <riscv.h>
#include <assert.h>

// 返回关闭前中断是否开启；若本来关闭则不改变状态。
static inline bool __intr_save(void)
{
    if (read_csr(sstatus) & SSTATUS_SIE)
    {
        intr_disable();
        return 1;
    }
    return 0;
}

// 依据保存的 flag 恢复：只有原先开启才重新开启。
static inline void __intr_restore(bool flag)
{
    if (flag)
    {
        intr_enable();
    }
}

#define local_intr_save(x) \
    do                     \
    {                      \
        x = __intr_save(); \
    } while (0)
#define local_intr_restore(x) __intr_restore(x);

typedef volatile bool lock_t;

static inline void
lock_init(lock_t *lock)
{
    *lock = 0;
}

// 原子地设置锁位并返回是否成功取得；调用者需要持锁访问受保护的数据。
static inline bool
try_lock(lock_t *lock)
{
    return !test_and_set_bit(0, lock);
}

// 获取失败时让调度器运行其他进程，直到取得锁；调用者负责对应 unlock。
static inline void
lock(lock_t *lock)
{
    while (!try_lock(lock))
    {
        schedule();
    }
}

// 清除已持有的锁位；解锁未锁定对象视为内核错误。
static inline void
unlock(lock_t *lock)
{
    if (!test_and_clear_bit(0, lock))
    {
        panic("Unlock failed.\n");
    }
}

#endif /* !__KERN_SYNC_SYNC_H__ */
