// 文件导读：内核堆分配器，PCB、mm 和 VMA 等小对象通过 kmalloc/kfree 使用它。
// 本文件保留所用 SLOB 实现的来源说明；底层物理页来自 pmm.c 的 alloc_pages。
// 先看 kmalloc/__kmalloc 和 kfree，再看小块 slob_alloc/slob_free 与大块链表。
#include <defs.h>
#include <list.h>
#include <memlayout.h>
#include <assert.h>
#include <kmalloc.h>
#include <sync.h>
#include <pmm.h>
#include <stdio.h>

/*
 * SLOB Allocator: Simple List Of Blocks
 *
 * Matt Mackall <mpm@selenic.com> 12/30/03
 *
 * How SLOB works:
 *
 * The core of SLOB is a traditional K&R style heap allocator, with
 * support for returning aligned objects. The granularity of this
 * allocator is 8 bytes on x86, though it's perhaps possible to reduce
 * this to 4 if it's deemed worth the effort. The slob heap is a
 * singly-linked list of pages from __get_free_page, grown on demand
 * and allocation from the heap is currently first-fit.
 *
 * Above this is an implementation of kmalloc/kfree. Blocks returned
 * from kmalloc are 8-byte aligned and prepended with a 8-byte header.
 * If kmalloc is asked for objects of PAGE_SIZE or larger, it calls
 * __get_free_pages directly so that it can return page-aligned blocks
 * and keeps a linked list of such pages and their orders. These
 * objects are detected in kfree() by their page alignment.
 *
 * SLAB is emulated on top of SLOB by simply calling constructors and
 * destructors for every SLAB allocation. Objects are returned with
 * the 8-byte alignment unless the SLAB_MUST_HWCACHE_ALIGN flag is
 * set, in which case the low-level allocator will fragment blocks to
 * create the proper alignment. Again, objects of page-size or greater
 * are allocated by calling __get_free_pages. As SLAB objects know
 * their size, no separate size bookkeeping is necessary and there is
 * essentially no allocation space overhead.
 */

// some helper
#define spin_lock_irqsave(l, f) local_intr_save(f)
#define spin_unlock_irqrestore(l, f) local_intr_restore(f)
typedef unsigned int gfp_t;
#ifndef PAGE_SIZE
#define PAGE_SIZE PGSIZE
#endif

#ifndef L1_CACHE_BYTES
#define L1_CACHE_BYTES 64
#endif

#ifndef ALIGN
#define ALIGN(addr, size) (((addr) + (size) - 1) & (~((size) - 1)))
#endif

struct slob_block
{
	int units;
	struct slob_block *next;
};
typedef struct slob_block slob_t;

#define SLOB_UNIT sizeof(slob_t)
#define SLOB_UNITS(size) (((size) + SLOB_UNIT - 1) / SLOB_UNIT)
#define SLOB_ALIGN L1_CACHE_BYTES

struct bigblock
{
	int order;
	void *pages;
	struct bigblock *next;
};
typedef struct bigblock bigblock_t;

static slob_t arena = {.next = &arena, .units = 1};
static slob_t *slobfree = &arena;
static bigblock_t *bigblocks;
static size_t slob_pages;
static size_t live_bytes;

// 申请 2^order 个连续物理页并返回其内核地址；失败返回 NULL。
static void *__slob_get_free_pages(gfp_t gfp, int order)
{
	struct Page *page = alloc_pages(1 << order);
	if (!page)
		return NULL;
	return page2kva(page);
}

#define __slob_get_free_page(gfp) __slob_get_free_pages(gfp, 0)

// 按与申请相同的 order，将对应连续页归还物理页分配器。
static inline void __slob_free_pages(unsigned long kva, int order)
{
	free_pages(kva2page((void *)kva), 1 << order);
}

static void slob_free(void *b, int size);

// 从循环空闲链中以 First Fit 分配小块，size 是字节数，align 为可选对齐量。
// 例：某块有 8 个单位，需要 3 个且无对齐损耗，则取前 3 单位，余下 5 单位留链上。
// 遍历一圈仍不足时向物理页分配器申请一页并加入空闲链；失败返回 NULL。
static void *slob_alloc(size_t size, gfp_t gfp, int align)
{
	assert((size + SLOB_UNIT) < PAGE_SIZE);

	slob_t *prev, *cur, *aligned = 0;
	int delta = 0, units = SLOB_UNITS(size);
	unsigned long flags;

	// ===== 1. 保护链表并寻找可容纳数据及对齐空隙的第一个空闲块 =====
	spin_lock_irqsave(&slob_lock, flags);
	prev = slobfree;
	for (cur = prev->next;; prev = cur, cur = cur->next)
	{
		if (align)
		{
			aligned = (slob_t *)ALIGN((unsigned long)cur, align);
			delta = aligned - cur;
		}
		// ===== 2. 必要时拆分对齐前缀与尾部，再将分配块从空闲链摘下 =====
		if (cur->units >= units + delta)
		{ /* room enough? */
			if (delta)
			{ /* need to fragment head to align? */
				aligned->units = cur->units - delta;
				aligned->next = cur->next;
				cur->next = aligned;
				cur->units = delta;
				prev = cur;
				cur = aligned;
			}

			if (cur->units == units)	/* exact fit? */
				prev->next = cur->next; /* unlink */
			else
			{ /* fragment */
				prev->next = cur + units;
				prev->next->units = cur->units - units;
				prev->next->next = cur->next;
				cur->units = units;
			}

			slobfree = prev;
			spin_unlock_irqrestore(&slob_lock, flags);
			return cur;
		}
		// ===== 3. 已绕完整圈仍未命中：暂时解锁，申请一页并重新尝试 =====
		if (cur == slobfree)
		{
			spin_unlock_irqrestore(&slob_lock, flags);

			if (size == PAGE_SIZE) /* trying to shrink arena? */
				return 0;

			cur = (slob_t *)__slob_get_free_page(gfp);
			if (!cur)
				return 0;
			slob_pages++;

			slob_free(cur, PAGE_SIZE);
			spin_lock_irqsave(&slob_lock, flags);
			cur = slobfree;
		}
	}
}

// 将小块按地址插回循环链，合并相邻前后块。size=0 表示沿用块头记录的单位数。
// 例：[A,B) 和 [C,D) 空闲，释放相邻的 [B,C) 后可合并成 [A,D)。
static void slob_free(void *block, int size)
{
	slob_t *cur, *b = (slob_t *)block;
	unsigned long flags;

	if (!block)
		return;

	if (size)
		b->units = SLOB_UNITS(size);

	// ===== 1. 在循环链中找到地址顺序上的插入点，注意首尾回绕 =====
	/* Find reinsertion point */
	spin_lock_irqsave(&slob_lock, flags);
	for (cur = slobfree; !(b > cur && b < cur->next); cur = cur->next)
		if (cur >= cur->next && (b > cur || b < cur->next))
			break;

	// ===== 2. 先合并后邻，再合并前邻；最后更新空闲链游标 =====
	if (b + b->units == cur->next)
	{
		b->units += cur->next->units;
		b->next = cur->next->next;
	}
	else
		b->next = cur->next;

	if (cur + cur->units == b)
	{
		cur->units += b->units;
		cur->next = b->next;
	}
	else
		cur->next = b;

	slobfree = cur;

	spin_unlock_irqrestore(&slob_lock, flags);
}

// 初始化入口目前只打印所用分配器，静态空闲链头在定义时已初始化。
void slob_init(void)
{
	cprintf("use SLOB allocator\n");
}

// pmm_init 调用此入口完成堆分配器初始化。
inline void
kmalloc_init(void)
{
	slob_init();
	cprintf("kmalloc_init() succeeded!\n");
}

// 返回当前 kmalloc 记账中的已分配字节数，按 ksize 的实际块大小计数。
size_t
slob_allocated(void)
{
	return live_bytes;
}

// 对外暴露堆活跃字节数，供 init_main 的资源回收检查使用。
size_t
kallocated(void)
{
	return slob_allocated();
}

// 返回 SLOB 从物理分配器取得的 arena 页数，供资源回收检查使用。
size_t kmalloc_reserved_pages(void)
{
	return slob_pages;
}

// 返回使 PGSIZE * 2^order 至少覆盖 size 的最小阶数；例如 4097 字节需要 order=1。
static int find_order(int size)
{
	int order = 0;
	for (size_t bytes = PGSIZE; bytes < (size_t)size; bytes <<= 1) order++;
	return order;
}

// 小请求从 SLOB 分配并在返回指针前保留块头；较大请求按 2^order 页申请，
// 并登记 bigblock，以便 kfree 按同一阶数归还。失败返回 NULL。
static void *__kmalloc(size_t size, gfp_t gfp)
{
	slob_t *m;
	bigblock_t *bb;
	unsigned long flags;

	// ===== 1. 小块使用 SLOB；大块先为 bigblock 描述符分配空间 =====
	if (size < PAGE_SIZE - SLOB_UNIT)
	{
		m = slob_alloc(size + SLOB_UNIT, gfp, 0);
		return m ? (void *)(m + 1) : 0;
	}

	bb = slob_alloc(sizeof(bigblock_t), gfp, 0);
	if (!bb)
		return 0;

	// ===== 2. 大块按页分配并登记；物理页不足时释放描述符 =====
	bb->order = find_order(size);
	bb->pages = (void *)__slob_get_free_pages(gfp, bb->order);

	if (bb->pages)
	{
		spin_lock_irqsave(&block_lock, flags);
		bb->next = bigblocks;
		bigblocks = bb;
		spin_unlock_irqrestore(&block_lock, flags);
		return bb->pages;
	}

	slob_free(bb, sizeof(bigblock_t));
	return 0;
}

// 对外分配入口：成功后在本地中断保护下把实际块大小加入 live_bytes。
void *
kmalloc(size_t size)
{
	void *block = __kmalloc(size, 0);
	if (block != NULL) {
		bool intr_flag;
		local_intr_save(intr_flag);
		live_bytes += ksize(block);
		local_intr_restore(intr_flag);
	}
	return block;
}

// 释放 kmalloc 返回的块；先扣除记账，再根据页对齐和 bigblocks 判断大小块路径。
// 例：大块命中链表则先摘链，再归还 2^order 页和描述符；小块归还 SLOB 空闲链。
void kfree(void *block)
{
	bigblock_t *bb, **last = &bigblocks;
	unsigned long flags;

	if (!block)
		return;
	bool intr_flag;
	local_intr_save(intr_flag);
	unsigned int bytes = ksize(block);
	assert(bytes <= live_bytes);
	live_bytes -= bytes;
	local_intr_restore(intr_flag);

	// ===== 1. 页对齐的地址可能是大块，需在 bigblocks 中进一步确认 =====
	if (!((unsigned long)block & (PAGE_SIZE - 1)))
	{
		/* might be on the big block list */
		spin_lock_irqsave(&block_lock, flags);
		for (bb = bigblocks; bb; last = &bb->next, bb = bb->next)
		{
			if (bb->pages == block)
			{
				*last = bb->next;
				spin_unlock_irqrestore(&block_lock, flags);
				__slob_free_pages((unsigned long)block, bb->order);
				slob_free(bb, sizeof(bigblock_t));
				return;
			}
		}
		spin_unlock_irqrestore(&block_lock, flags);
	}

	// ===== 2. 非大块则退回一个单位取得块头，再由 slob_free 合并 =====
	slob_free((slob_t *)block - 1, 0);
	return;
}

// 返回已分配块实际占用的记账大小；大块按页阶数，小块读取指针前的块头。
unsigned int ksize(const void *block)
{
	bigblock_t *bb;
	unsigned long flags;

	if (!block)
		return 0;

	if (!((unsigned long)block & (PAGE_SIZE - 1)))
	{
		spin_lock_irqsave(&block_lock, flags);
		for (bb = bigblocks; bb; bb = bb->next)
			if (bb->pages == block)
			{
				spin_unlock_irqrestore(&slob_lock, flags);
				return PAGE_SIZE << bb->order;
			}
		spin_unlock_irqrestore(&block_lock, flags);
	}

	return ((slob_t *)block - 1)->units * SLOB_UNIT;
}
