// 文件导读：物理页管理与 Sv39 页表操作。default_pmm.c 提供空闲页分配算法；
// 本文件包装分配接口、建立映射，供 vmm.c 和 proc.c 的加载、fork、退出使用。
// 推荐先看 pmm_init/page_init，再看 get_pte、page_insert、copy_range、unmap_range。
#include <default_pmm.h>
#include <defs.h>
#include <error.h>
#include <kmalloc.h>
#include <memlayout.h>
#include <mmu.h>
#include <pmm.h>
#include <sbi.h>
#include <dtb.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>
#include <riscv.h>

// virtual address of physical page array
struct Page *pages;
// amount of physical memory (in pages)
size_t npage = 0;
// The kernel image is mapped at VA=KERNBASE and PA=info.base
uint_t va_pa_offset;
// memory starts at 0x80000000 in RISC-V
const size_t nbase = DRAM_BASE / PGSIZE;

// virtual address of boot-time page directory
pde_t *boot_pgdir_va = NULL;
// physical address of boot-time page directory
uintptr_t boot_pgdir_pa;

// physical memory management
const struct pmm_manager *pmm_manager;

static void check_alloc_page(void);
static void check_pgdir(void);
static void check_boot_pgdir(void);

// init_pmm_manager - initialize a pmm_manager instance
// 选择本工程的 First Fit 管理器并初始化空闲链表。
static void init_pmm_manager(void)
{
    pmm_manager = &default_pmm_manager;
    cprintf("memory management: %s\n", pmm_manager->name);
    pmm_manager->init();
}

// init_memmap - call pmm->init_memmap to build Page struct for free memory
// 把从 base 起连续 n 个物理页交给具体分配器管理。
static void init_memmap(struct Page *base, size_t n)
{
    pmm_manager->init_memmap(base, n);
}

// alloc_pages - call pmm->alloc_pages to allocate a continuous n*PAGESIZE
// memory
// 在本地中断保护下向分配器申请 n 个连续物理页，返回首页 Page 或 NULL。
struct Page *alloc_pages(size_t n)
{
    struct Page *page = NULL;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        page = pmm_manager->alloc_pages(n);
    }
    local_intr_restore(intr_flag);
    return page;
}

// free_pages - call pmm->free_pages to free a continuous n*PAGESIZE memory
// 将 base 开始的 n 个连续页归还分配器；具体合并由 default_pmm.c 负责。
void free_pages(struct Page *base, size_t n)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        pmm_manager->free_pages(base, n);
    }
    local_intr_restore(intr_flag);
}

// nr_free_pages - call pmm->nr_free_pages to get the size (nr*PAGESIZE)
// of current free memory
// 返回当前可用的物理页数，不是字节数。
size_t nr_free_pages(void)
{
    size_t ret;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        ret = pmm_manager->nr_free_pages();
    }
    local_intr_restore(intr_flag);
    return ret;
}

//lab2 已恢复物理页初始化。
// 根据设备树提供的物理内存范围初始化 Page 数组，保留内核和 Page 数组占用区，
// 将其后的完整页面加入空闲链表。输入来自 dtb.c，结果供后续所有页分配使用。
static void page_init(void)
{
    // ===== 1. 计算物理内存末尾和页描述符数组的位置 =====
    extern char end[];
    uint64_t mem_begin = get_memory_base();
    uint64_t mem_size = get_memory_size();
    uint64_t mem_end = mem_begin + mem_size;
    npage = mem_end / PGSIZE;
    va_pa_offset = PHYSICAL_MEMORY_OFFSET;
    pages = (struct Page *)ROUNDUP((uintptr_t)end, PGSIZE);
    size_t nr_dram_pages = mem_size / PGSIZE;
    for (struct Page *p = pages; p < pages + nr_dram_pages; p++) {
        SetPageReserved(p);
    }
    // ===== 2. 页描述符数组之后按页对齐，余下区域交给分配器 =====
    uintptr_t used_end = ROUNDUP(PADDR(pages) + nr_dram_pages * sizeof(struct Page), PGSIZE);
    assert(used_end < mem_end);
    init_memmap(pa2page(used_end), (mem_end - used_end) / PGSIZE);
}

// boot_map_segment - setup&enable the paging mechanism
// parameters
//  la:   linear address of this memory need to map (after x86 segment map)
//  size: memory size
//  pa:   physical address of this memory
//  perm: permission of this memory
// 将启动用的虚拟区间映射到连续物理区间；两端页内偏移须相同。
// 覆盖页数向上取整，再逐页取得叶子 PTE 并设置物理页号与权限。
static void boot_map_segment(pde_t *pgdir, uintptr_t la, size_t size,
                             uintptr_t pa, uint32_t perm)
{
    assert(PGOFF(la) == PGOFF(pa));
    size_t n = ROUNDUP(size + PGOFF(la), PGSIZE) / PGSIZE;
    la = ROUNDDOWN(la, PGSIZE);
    pa = ROUNDDOWN(pa, PGSIZE);
    for (; n > 0; n--, la += PGSIZE, pa += PGSIZE)
    {
        pte_t *ptep = get_pte(pgdir, la, 1);
        assert(ptep != NULL);
        *ptep = pte_create(pa >> PGSHIFT, PTE_V | perm);
    }
}

// boot_alloc_page - allocate one page using pmm->alloc_pages(1)
// return value: the kernel virtual address of this allocated page
// note: this function is used to get the memory for PDT(Page Directory
// Table)&PT(Page Table)
// 启动阶段分配一个页并返回内核虚拟地址；失败直接 panic。
static void *boot_alloc_page(void)
{
    struct Page *p = alloc_page();
    if (p == NULL)
    {
        panic("boot_alloc_page failed.\n");
    }
    return page2kva(p);
}

// pmm_init - setup a pmm to manage physical memory, build PDT&PT to setup
// paging mechanism
//         - check the correctness of pmm & paging mechanism, print PDT&PT
// 内核启动入口：初始化分配器和物理页，检查分配、启动页表，再初始化内核堆。
void pmm_init(void)
{
    // We need to alloc/free the physical memory (granularity is 4KB or other
    // size).
    // So a framework of physical memory manager (struct pmm_manager)is defined
    // in pmm.h
    // First we should init a physical memory manager(pmm) based on the
    // framework.
    // Then pmm can alloc/free the physical memory.
    // Now the first_fit/best_fit/worst_fit/buddy_system pmm are available.
    init_pmm_manager();

    // detect physical memory space, reserve already used memory,
    // then use pmm->init_memmap to create free page list
    page_init();

    // use pmm->check to verify the correctness of the alloc/free function in a
    // pmm
    check_alloc_page();

    // create boot_pgdir, an initial page directory(Page Directory Table, PDT)
    extern char boot_page_table_sv39[];
    boot_pgdir_va = (pte_t *)boot_page_table_sv39;
    boot_pgdir_pa = PADDR(boot_pgdir_va);

    check_pgdir();

    static_assert(KERNBASE % PTSIZE == 0 && KERNTOP % PTSIZE == 0);

    // now the basic virtual memory map(see memalyout.h) is established.
    // check the correctness of the basic virtual memory map.
    check_boot_pgdir();

    kmalloc_init();
}

// get_pte - get pte and return the kernel virtual address of this pte for la
//        - if the PT contians this pte didn't exist, alloc a page for PT
// parameter:
//  pgdir:  the kernel virtual base address of PDT
//  la:     the linear address need to map
//  create: a logical value to decide if alloc a page for PT
// return vaule: the kernel virtual address of this pte
// 从 pgdir 按 Sv39 的 PDX1、PDX0、PTX 查找 la 的叶子 PTE 地址；
// create 为真时缺少中间页表就分配清零并登记，失败或不允许创建时返回 NULL。
// 例：两条虚拟地址处于同一末级页表时，共用前两级索引，仅 PTX 不同。
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)
{
    // ===== 1. 查根目录项，缺失时分配中间目录页 =====
    pde_t *pdep1 = &pgdir[PDX1(la)];
    if (!(*pdep1 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        *pdep1 = ptd_create(page2ppn(page));
    }

    // ===== 2. 查下一目录项，缺失时分配末级页表；新表先清零 =====
    pde_t *pdep0 = &((pde_t *)KADDR(PDE_ADDR(*pdep1)))[PDX0(la)];
    if (!(*pdep0 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        *pdep0 = ptd_create(page2ppn(page));
    }
    // ===== 3. 返回叶子项的地址；调用者负责设置物理页及权限 =====
    return &((pte_t *)KADDR(PDE_ADDR(*pdep0)))[PTX(la)];
}

// get_page - get related Page struct for linear address la using PDT pgdir
// 查询 la 的有效映射并返回对应 Page；可选返回 PTE 指针，不创建缺失页表。
struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep_store != NULL)
    {
        *ptep_store = ptep;
    }
    if (ptep != NULL && *ptep & PTE_V)
    {
        return pte2page(*ptep);
    }
    return NULL;
}

// page_remove_pte - free an Page sturct which is related linear address la
//                - and clean(invalidate) pte which is related linear address la
// note: PT is changed, so the TLB need to be invalidate
// 撤销一个有效叶子映射：减少物理页引用，归零时归还，再清 PTE 并刷新 TLB。
static inline void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    if (*ptep & PTE_V)
    {
        struct Page *page = pte2page(*ptep);
        page_ref_dec(page);
        if (page_ref(page) == 0)
        {
            free_page(page);
        }
        *ptep = 0;
        tlb_invalidate(pgdir, la);
    }
}

// 对页对齐的用户区间 [start,end) 撤销叶子映射。没有末级表时跳过一个 PTSIZE；
// 这里只处理叶子页，vmm.c 随后调用 exit_range 清理已空的下级页表。
void unmap_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        pte_t *ptep = get_pte(pgdir, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep != 0)
        {
            page_remove_pte(pgdir, start, ptep);
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
}

// 清理指定用户区间中已空的页表页，调用前应先用 unmap_range 清除叶子映射。
// 例：一个末级表仍有别的有效项时保留；全空才释放，父目录也要整体检查后释放。
void exit_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));
    for (uintptr_t addr = ROUNDDOWN(start, PTSIZE); addr < end; addr += PTSIZE) {
        pde_t *root = &pgdir[PDX1(addr)];
        if (!(*root & PTE_V)) continue;
        pde_t *pd = page2kva(pde2page(*root));
        pde_t *entry = &pd[PDX0(addr)];
        // ===== 1. 逐项确认末级表全空，避免误释放仍供其他区域使用的表 =====
        if (*entry & PTE_V) {
            pte_t *pt = page2kva(pde2page(*entry));
            bool empty = 1;
            for (int i = 0; i < NPTEENTRY; i++) {
                if (pt[i] & PTE_V) { empty = 0; break; }
            }
            if (empty) {
                free_page(pde2page(*entry));
                *entry = 0;
            }
        }
        // ===== 2. 末级表处理完后，再检查整个中间目录是否为空 =====
        bool empty = 1;
        for (int i = 0; i < NPDEENTRY; i++) {
            if (pd[i] & PTE_V) { empty = 0; break; }
        }
        if (empty) {
            free_page(pde2page(*root));
            *root = 0;
        }
    }
}


//lab5 function3 2411938 唐源（负责人）
// 将 from 在 [start,end) 中的有效用户映射复制到 to；范围须页对齐。
// share=false 时每页新分配并 memcpy；true 时映射同一物理页，保留原 R/W/X/U 权限。
// 普通 fork 经 dup_mmap 传 false。例：父页内容 7 被复制到子页后，两页互不影响。
// 成功 0，内存或插入失败返回错误；已完成部分由上层 copy_mm 的回滚路径清理。
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));
    // ===== 1. 顺序扫描父页表；缺少末级页表时跨过其覆盖范围 =====
    while (start < end) {
        pte_t *ptep = get_pte(from, start, 0);
        if (ptep == NULL) {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep & PTE_V) {
            // ===== 2. 取得源页，按 share 决定共享还是分配并复制整页 =====
            struct Page *src = pte2page(*ptep);
            struct Page *dst = share ? src : alloc_page();
            if (dst == NULL) return -E_NO_MEM;
            if (!share) memcpy(page2kva(dst), page2kva(src), PGSIZE);
            // ===== 3. 继承权限并登记子映射；插入失败只释放本次新分配的页 =====
            int ret = page_insert(to, dst, start, *ptep & (PTE_U | PTE_R | PTE_W | PTE_X));
            if (ret != 0) {
                if (!share) free_page(dst);
                return ret;
            }
        }
        start += PGSIZE;
    }
    return 0;
}


//lab4 已恢复页表映射与撤销。
// 将 la 映射到 page 并设置 perm，成功 0，缺页表且分配失败返回 -E_NO_MEM。
// 例：原映射为 A、新映射为 B：B 引用加一，A 引用减一并可能释放，最后刷新 TLB。
// 若新旧都是 A，先加再减以保持引用不变，避免误将仍在使用的 A 释放。
int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm)
{
    // ===== 1. 取得或创建叶子表项，为新页增加一个映射引用 =====
    pte_t *ptep = get_pte(pgdir, la, 1);
    if (ptep == NULL) return -E_NO_MEM;
    page_ref_inc(page);
    // ===== 2. 处理旧映射，再写入新页号与权限 =====
    if (*ptep & PTE_V) {
        if (pte2page(*ptep) == page) page_ref_dec(page);
        else page_remove_pte(pgdir, la, ptep);
    }
    *ptep = pte_create(page2ppn(page), perm | PTE_A | PTE_D);
    tlb_invalidate(pgdir, la);
    return 0;
}

// 删除单个地址的有效映射；不存在表项时无需操作。
void page_remove(pde_t *pgdir, uintptr_t la)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep != NULL) page_remove_pte(pgdir, la, ptep);
}


// invalidate a TLB entry, but only if the page tables being
// edited are the ones currently in use by the processor.
// 刷新 la 的地址翻译缓存；当前实现直接执行 sfence.vma，不检查 pgdir 是否当前表。
void tlb_invalidate(pde_t *pgdir, uintptr_t la)
{
    asm volatile("sfence.vma %0" : : "r"(la));
}

// pgdir_alloc_page - call alloc_page & page_insert functions to
//                  - allocate a page size memory & setup an addr map
//                  - pa<->la with linear address la and the PDT pgdir
// 分配一页并插入 la；插入失败则释放新页并返回 NULL，成功返回 Page。
struct Page *pgdir_alloc_page(pde_t *pgdir, uintptr_t la, uint32_t perm)
{
    struct Page *page = alloc_page();
    if (page != NULL)
    {
        if (page_insert(pgdir, page, la, perm) != 0)
        {
            free_page(page);
            return NULL;
        }
        // swap_map_swappable(check_mm_struct, la, page, 0);
        page->pra_vaddr = la;
        assert(page_ref(page) == 1);
        // cprintf("get No. %d  page: pra_vaddr %x, pra_link.prev %x,
        // pra_link_next %x in pgdir_alloc_page\n", (page-pages),
        // page->pra_vaddr,page->pra_page_link.prev,
        // page->pra_page_link.next);
    }

    return page;
}

static void check_alloc_page(void)
{
    pmm_manager->check();
    cprintf("check_alloc_page() succeeded!\n");
}

static void check_pgdir(void)
{
    // assert(npage <= KMEMSIZE / PGSIZE);
    // The memory starts at 2GB in RISC-V
    // so npage is always larger than KMEMSIZE / PGSIZE
    size_t nr_free_store;

    nr_free_store = nr_free_pages();

    assert(npage <= KERNTOP / PGSIZE);
    assert(boot_pgdir_va != NULL && (uint32_t)PGOFF(boot_pgdir_va) == 0);
    assert(get_page(boot_pgdir_va, 0x0, NULL) == NULL);

    struct Page *p1, *p2;
    p1 = alloc_page();
    assert(page_insert(boot_pgdir_va, p1, 0x0, 0) == 0);

    pte_t *ptep;
    assert((ptep = get_pte(boot_pgdir_va, 0x0, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert(page_ref(p1) == 1);

    ptep = (pte_t *)KADDR(PDE_ADDR(boot_pgdir_va[0]));
    ptep = (pte_t *)KADDR(PDE_ADDR(ptep[0])) + 1;
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == ptep);

    p2 = alloc_page();
    assert(page_insert(boot_pgdir_va, p2, PGSIZE, PTE_U | PTE_W) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(*ptep & PTE_U);
    assert(*ptep & PTE_W);
    assert((boot_pgdir_va[0] & (PTE_U | PTE_A | PTE_D)) == 0);
    assert(page_ref(p2) == 1);

    assert(page_insert(boot_pgdir_va, p1, PGSIZE, 0) == 0);
    assert(page_ref(p1) == 2);
    assert(page_ref(p2) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert((*ptep & PTE_U) == 0);

    page_remove(boot_pgdir_va, 0x0);
    assert(page_ref(p1) == 1);
    assert(page_ref(p2) == 0);

    page_remove(boot_pgdir_va, PGSIZE);
    assert(page_ref(p1) == 0);
    assert(page_ref(p2) == 0);

    assert(page_ref(pde2page(boot_pgdir_va[0])) == 1);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_pgdir() succeeded!\n");
}

static void check_boot_pgdir(void)
{
    size_t nr_free_store;
    pte_t *ptep;
    int i;

    nr_free_store = nr_free_pages();

    for (i = ROUNDDOWN(KERNBASE, PGSIZE); i < npage * PGSIZE; i += PGSIZE)
    {
        assert((ptep = get_pte(boot_pgdir_va, (uintptr_t)KADDR(i), 0)) != NULL);
        assert(PTE_ADDR(*ptep) == i);
    }

    assert(boot_pgdir_va[0] == 0);

    struct Page *p;
    p = alloc_page();
    assert(page_insert(boot_pgdir_va, p, 0x100, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 1);
    assert(page_insert(boot_pgdir_va, p, 0x100 + PGSIZE, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 2);

    const char *str = "ucore: Hello world!!";
    strcpy((void *)0x100, str);
    assert(strcmp((void *)0x100, (void *)(0x100 + PGSIZE)) == 0);

    *(char *)(page2kva(p) + 0x100) = '\0';
    assert(strlen((const char *)0x100) == 0);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(p);
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_boot_pgdir() succeeded!\n");
}

// perm2str - use string 'u,r,w,-' to present the permission
// 旧版打印辅助函数：根据 U/W 位生成静态字符串，中间的 r 固定显示；
// 当前 print_pgdir 直接打印 flags，并未调用本函数。
static const char *perm2str(int perm)
{
    static char str[4];
    str[0] = (perm & PTE_U) ? 'u' : '-';
    str[1] = 'r';
    str[2] = (perm & PTE_W) ? 'w' : '-';
    str[3] = '\0';
    return str;
}

// get_pgtable_items - In [left, right] range of PDT or PT, find a continuous
// linear addr space
//                  - (left_store*X_SIZE~right_store*X_SIZE) for PDT or PT
//                  - X_SIZE=PTSIZE=4M, if PDT; X_SIZE=PGSIZE=4K, if PT
// paramemters:
//  left:        no use ???
//  right:       the high side of table's range
//  start:       the low side of table's range
//  table:       the beginning addr of table
//  left_store:  the pointer of the high side of table's next range
//  right_store: the pointer of the low side of table's next range
//  return value: 0 - not a invalid item range, perm - a valid item range with
//  perm permission
// 旧版页表打印辅助函数：从 start 开始跳过无效项，收集连续权限相同的项，
// 通过 left_store/right_store 返回半开下标范围；当前 print_pgdir 没有调用它。
static int get_pgtable_items(size_t left, size_t right, size_t start,
                             uintptr_t *table, size_t *left_store,
                             size_t *right_store)
{
    if (start >= right)
    {
        return 0;
    }
    while (start < right && !(table[start] & PTE_V))
    {
        start++;
    }
    if (start < right)
    {
        if (left_store != NULL)
        {
            *left_store = start;
        }
        int perm = (table[start++] & PTE_USER);
        while (start < right && (table[start] & PTE_USER) == perm)
        {
            start++;
        }
        if (right_store != NULL)
        {
            *right_store = start;
        }
        return perm;
    }
    return 0;
}

// 打印当前用户 mm 的页表；没有用户 mm 时打印启动页表。用户 sys_pgdir 可调用。
// 例：末级相邻两页权限位相同时合并为一个地址范围，flags 是原始 PTE 低 10 位。
void print_pgdir(void)
{
    // ===== 1. 选择根页表，逐项遍历 Sv39 的三层结构 =====
    pde_t *root = current != NULL && current->mm != NULL ? current->mm->pgdir : boot_pgdir_va;
    cprintf("page directory %p\n", root);
    for (size_t i = 0; i < NPDEENTRY; i++) {
        if (!(root[i] & PTE_V)) continue;
        uintptr_t base = (uintptr_t)i << PDX1SHIFT;
        // Sv39 虚拟地址的第 38 位为 1 时，向高位符号扩展得到规范高地址。
        if (i & 0x100) base |= 0xffffff8000000000ULL;
        if (root[i] & (PTE_R | PTE_W | PTE_X)) {
            cprintf("  %016lx-%016lx flags=%03lx\n", base, base + PDSIZE, root[i] & 0x3ff);
            continue;
        }
        pde_t *pd = page2kva(pde2page(root[i]));
        for (size_t j = 0; j < NPDEENTRY; j++) {
            if (!(pd[j] & PTE_V)) continue;
            uintptr_t block = base + ((uintptr_t)j << PDX0SHIFT);
            if (pd[j] & (PTE_R | PTE_W | PTE_X)) {
                cprintf("  %016lx-%016lx flags=%03lx\n", block, block + PTSIZE, pd[j] & 0x3ff);
                continue;
            }
            pte_t *pt = page2kva(pde2page(pd[j]));
            // ===== 2. 合并相邻且低位标志相同的有效叶子项，减少重复输出 =====
            size_t k = 0;
            while (k < NPTEENTRY) {
                if (!(pt[k] & PTE_V)) { k++; continue; }
                size_t first = k;
                uintptr_t flags = pt[k] & 0x3ff;
                while (++k < NPTEENTRY && (pt[k] & 0x3ff) == flags) { }
                cprintf("  %016lx-%016lx flags=%03lx\n", block + first * PGSIZE,
                        block + k * PGSIZE, flags);
            }
        }
    }
}
