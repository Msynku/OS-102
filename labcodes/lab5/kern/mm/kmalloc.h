// 文件导读：内核堆分配、释放与记账接口；PCB/VMA 分配调用，算法见 kmalloc.c。
#ifndef __KERN_MM_KMALLOC_H__
#define __KERN_MM_KMALLOC_H__

#include <defs.h>

#define KMALLOC_MAX_ORDER 10

void kmalloc_init(void);

void *kmalloc(size_t n);
void kfree(void *objp);

size_t kallocated(void);
size_t kmalloc_reserved_pages(void);
unsigned int ksize(const void *block);

#endif /* !__KERN_MM_KMALLOC_H__ */
