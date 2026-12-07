// 文件导读：用户虚拟地址空间管理。mm_struct 管理一组有序 VMA，VMA 描述
// 合法区间及读写执行权限；实际页面映射和释放由 pmm.c 完成。
// 建议从 mm_create、mm_map、find_vma 读起，再看 dup_mmap、exit_mmap 和用户指针检查。
// proc.c 的装载、fork、exit/wait 分别依赖这里的区域建立、复制、释放和检查。
#include <vmm.h>
#include <sync.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <error.h>
#include <pmm.h>
#include <riscv.h>
#include <kmalloc.h>

/*
  vmm design include two parts: mm_struct (mm) & vma_struct (vma)
  mm is the memory manager for the set of continuous virtual memory
  area which have the same PDT. vma is a continuous virtual memory area.
  There a linear link list for vma & a redblack link list for vma in mm.
---------------
  mm related functions:
   golbal functions
     struct mm_struct * mm_create(void)
     void mm_destroy(struct mm_struct *mm)
     int do_pgfault(struct mm_struct *mm, uint32_t error_code, uintptr_t addr)
--------------
  vma related functions:
   global functions
     struct vma_struct * vma_create (uintptr_t vm_start, uintptr_t vm_end,...)
     void insert_vma_struct(struct mm_struct *mm, struct vma_struct *vma)
     struct vma_struct * find_vma(struct mm_struct *mm, uintptr_t addr)
   local functions
     inline void check_vma_overlap(struct vma_struct *prev, struct vma_struct *next)
---------------
   check correctness functions
     void check_vmm(void);
     void check_vma_struct(void);
     void check_pgfault(void);
*/

static void check_vmm(void);
static void check_vma_struct(void);

// mm_create -  alloc a mm_struct & initialize it.
// 创建空地址空间管理对象，引用计数初始为 0；成功返回 mm，内存不足返回 NULL。
// 这里不分配根页表，调用者还需通过 setup_pgdir 建立它。
struct mm_struct *
mm_create(void)
{
    struct mm_struct *mm = kmalloc(sizeof(struct mm_struct));

    if (mm != NULL)
    {
        list_init(&(mm->mmap_list));
        mm->mmap_cache = NULL;
        mm->pgdir = NULL;
        mm->map_count = 0;

        mm->sm_priv = NULL;

        set_mm_count(mm, 0);
        lock_init(&(mm->mm_lock));
    }
    return mm;
}

// vma_create - alloc a vma_struct & initialize it. (addr range: vm_start~vm_end)
// 分配并记录半开区间 [vm_start,vm_end) 及权限，尚未插入任何 mm，也不分配用户页。
struct vma_struct *
vma_create(uintptr_t vm_start, uintptr_t vm_end, uint32_t vm_flags)
{
    struct vma_struct *vma = kmalloc(sizeof(struct vma_struct));

    if (vma != NULL)
    {
        vma->vm_start = vm_start;
        vma->vm_end = vm_end;
        vma->vm_flags = vm_flags;
    }
    return vma;
}

// find_vma - find a vma  (vma->vm_start <= addr <= vma_vm_end)
// 返回真正包含 addr 的 VMA，找不到或 mm 为 NULL 返回 NULL；结束地址不包含。
// 例：[100,200) 包含 199 但不包含 200；先查最近使用缓存，未命中再遍历链表。
struct vma_struct *
find_vma(struct mm_struct *mm, uintptr_t addr)
{
    struct vma_struct *vma = NULL;
    if (mm != NULL)
    {
        // ===== 1. 先查上次命中的区域；局部访问常会连续命中同一 VMA =====
        vma = mm->mmap_cache;
        if (!(vma != NULL && vma->vm_start <= addr && vma->vm_end > addr))
        {
            // ===== 2. 缓存未命中时扫描；命中后更新缓存供下次复用 =====
            bool found = 0;
            list_entry_t *list = &(mm->mmap_list), *le = list;
            while ((le = list_next(le)) != list)
            {
                vma = le2vma(le, list_link);
                if (vma->vm_start <= addr && addr < vma->vm_end)
                {
                    found = 1;
                    break;
                }
            }
            if (!found)
            {
                vma = NULL;
            }
        }
        if (vma != NULL)
        {
            mm->mmap_cache = vma;
        }
    }
    return vma;
}

// check_vma_overlap - check if vma1 overlaps vma2 ?
// 插入时断言前后区间有效且不重叠；相邻的 [a,b)、[b,c) 是允许的。
static inline void
check_vma_overlap(struct vma_struct *prev, struct vma_struct *next)
{
    assert(prev->vm_start < prev->vm_end);
    assert(prev->vm_end <= next->vm_start);
    assert(next->vm_start < next->vm_end);
}

// insert_vma_struct -insert vma in mm's list link
// 按起始地址将新 VMA 插入 mm 的有序双向链表，检查两侧不重叠并增加 map_count。
// 例：原有 [0,10)、[20,30)，插入 [10,20) 后顺序为三段相邻区间。
void insert_vma_struct(struct mm_struct *mm, struct vma_struct *vma)
{
    assert(vma->vm_start < vma->vm_end);
    list_entry_t *list = &(mm->mmap_list);
    list_entry_t *le_prev = list, *le_next;

    // ===== 1. 寻找应插入的位置，再检查前驱和后继区间 =====
    list_entry_t *le = list;
    while ((le = list_next(le)) != list)
    {
        struct vma_struct *mmap_prev = le2vma(le, list_link);
        if (mmap_prev->vm_start > vma->vm_start)
        {
            break;
        }
        le_prev = le;
    }

    le_next = list_next(le_prev);

    /* check overlap */
    if (le_prev != list)
    {
        check_vma_overlap(le2vma(le_prev, list_link), vma);
    }
    if (le_next != list)
    {
        check_vma_overlap(vma, le2vma(le_next, list_link));
    }

    // ===== 2. 建立 VMA 与 mm 的归属关系并更新链表/计数 =====
    vma->vm_mm = mm;
    list_add_after(le_prev, &(vma->list_link));

    mm->map_count++;
}

// mm_destroy - free mm and mm internal fields
// 引用计数为零后释放 VMA 描述符和 mm 本身；实际页面/页表应由调用者事先释放。
void mm_destroy(struct mm_struct *mm)
{
    assert(mm_count(mm) == 0);

    list_entry_t *list = &(mm->mmap_list), *le;
    while ((le = list_next(list)) != list)
    {
        list_del(le);
        kfree(le2vma(le, list_link)); // kfree vma
    }
    kfree(mm); // kfree mm
    mm = NULL;
}

// 为用户地址范围创建 VMA；addr/len 向页面边界扩展，vm_flags 给出区域权限。
// 成功返回 0 并可通过 vma_store 返回 VMA；地址不合法或分配失败返回错误。
// 例：页大小 4096 时 [0x202101,0x203101) 扩展为 [0x202000,0x204000)。
// 本函数建立区域描述，不在此处为每一页分配物理内存。
int mm_map(struct mm_struct *mm, uintptr_t addr, size_t len, uint32_t vm_flags,
           struct vma_struct **vma_store)
{
    // ===== 1. 页对齐并验证用户地址范围；已有区域冲突时拒绝或由插入断言发现 =====
    uintptr_t start = ROUNDDOWN(addr, PGSIZE), end = ROUNDUP(addr + len, PGSIZE);
    if (!USER_ACCESS(start, end))
    {
        return -E_INVAL;
    }

    assert(mm != NULL);

    int ret = -E_INVAL;

    struct vma_struct *vma;
    if ((vma = find_vma(mm, start)) != NULL && end > vma->vm_start)
    {
        goto out;
    }
    ret = -E_NO_MEM;

    // ===== 2. 创建描述符并加入有序链表，把结果交还调用者 =====
    if ((vma = vma_create(start, end, vm_flags)) == NULL)
    {
        goto out;
    }
    insert_vma_struct(mm, vma);
    if (vma_store != NULL)
    {
        *vma_store = vma;
    }
    ret = 0;

out:
    return ret;
}

//lab5 function3 2411938 唐源（负责人）
// 将 from 的各 VMA 描述和已映射页面复制到预先创建好页表的 to。
// 普通 fork 由 copy_mm 调用；成功返回 0，失败返回错误，由调用者回收部分结果。
// 例：父区域 [0x201000,0x203000) 有两个有效页面，则子区域保留同样范围/权限，
// copy_range(...,0) 为这两个页面分配独立物理页并复制原内容。
int dup_mmap(struct mm_struct *to, struct mm_struct *from)
{
    // ===== 1. 遍历父 VMA，先复制范围及权限，再复制该范围实际存在的页面 =====
    list_entry_t *list = &from->mmap_list, *le = list;
    while ((le = list_next(le)) != list) {
        struct vma_struct *vma = le2vma(le, list_link);
        struct vma_struct *copy = vma_create(vma->vm_start, vma->vm_end, vma->vm_flags);
        if (copy == NULL) return -E_NO_MEM;
        insert_vma_struct(to, copy);
        int ret = copy_range(to->pgdir, from->pgdir, vma->vm_start, vma->vm_end, 0);
        if (ret != 0) return ret;
    }
    return 0;
}



// 最后一个引用退出时清理 mm 的映射，要求 mm_count 已为 0；不释放 mm 自身。
// 两遍遍历：先撤销叶子映射/物理页，再释放变空的下级页表；调用者随后销毁 mm。
void exit_mmap(struct mm_struct *mm)
{
    assert(mm != NULL && mm_count(mm) == 0);
    pde_t *pgdir = mm->pgdir;
    list_entry_t *list = &(mm->mmap_list), *le = list;
    while ((le = list_next(le)) != list)
    {
        struct vma_struct *vma = le2vma(le, list_link);
        unmap_range(pgdir, vma->vm_start, vma->vm_end);
    }
    while ((le = list_next(le)) != list)
    {
        struct vma_struct *vma = le2vma(le, list_link);
        exit_range(pgdir, vma->vm_start, vma->vm_end);
    }
}

// 检查源范围后将 len 字节复制到内核目的地址；writable 要求源区域可写。
// 返回 1 成功、0 范围检查失败；mm==NULL 走 user_mem_check 的内核地址检查。
bool copy_from_user(struct mm_struct *mm, void *dst, const void *src, size_t len, bool writable)
{
    if (!user_mem_check(mm, (uintptr_t)src, len, writable))
    {
        return 0;
    }
    memcpy(dst, src, len);
    return 1;
}

// 检查用户目标范围可写后复制内核数据，返回 1/0；检查依据是 VMA 区间和权限。
bool copy_to_user(struct mm_struct *mm, void *dst, const void *src, size_t len)
{
    if (!user_mem_check(mm, (uintptr_t)dst, len, 1))
    {
        return 0;
    }
    memcpy(dst, src, len);
    return 1;
}

// vmm_init - initialize virtual memory management
//          - now just call check_vmm to check correctness of vmm
// 内核启动时运行 VMA 结构自检；此处没有启用注释掉的缺页自检。
void vmm_init(void)
{
    check_vmm();
}

// check_vmm - check correctness of vmm
static void
check_vmm(void)
{
    // size_t nr_free_pages_store = nr_free_pages();

    check_vma_struct();
    // check_pgfault();

    cprintf("check_vmm() succeeded.\n");
}

static void
check_vma_struct(void)
{
    // size_t nr_free_pages_store = nr_free_pages();

    struct mm_struct *mm = mm_create();
    assert(mm != NULL);

    int step1 = 10, step2 = step1 * 10;

    int i;
    for (i = step1; i >= 1; i--)
    {
        struct vma_struct *vma = vma_create(i * 5, i * 5 + 2, 0);
        assert(vma != NULL);
        insert_vma_struct(mm, vma);
    }

    for (i = step1 + 1; i <= step2; i++)
    {
        struct vma_struct *vma = vma_create(i * 5, i * 5 + 2, 0);
        assert(vma != NULL);
        insert_vma_struct(mm, vma);
    }

    list_entry_t *le = list_next(&(mm->mmap_list));

    for (i = 1; i <= step2; i++)
    {
        assert(le != &(mm->mmap_list));
        struct vma_struct *mmap = le2vma(le, list_link);
        assert(mmap->vm_start == i * 5 && mmap->vm_end == i * 5 + 2);
        le = list_next(le);
    }

    for (i = 5; i <= 5 * step2; i += 5)
    {
        struct vma_struct *vma1 = find_vma(mm, i);
        assert(vma1 != NULL);
        struct vma_struct *vma2 = find_vma(mm, i + 1);
        assert(vma2 != NULL);
        struct vma_struct *vma3 = find_vma(mm, i + 2);
        assert(vma3 == NULL);
        struct vma_struct *vma4 = find_vma(mm, i + 3);
        assert(vma4 == NULL);
        struct vma_struct *vma5 = find_vma(mm, i + 4);
        assert(vma5 == NULL);

        assert(vma1->vm_start == i && vma1->vm_end == i + 2);
        assert(vma2->vm_start == i && vma2->vm_end == i + 2);
    }

    for (i = 4; i >= 0; i--)
    {
        struct vma_struct *vma_below_5 = find_vma(mm, i);
        if (vma_below_5 != NULL)
        {
            cprintf("vma_below_5: i %x, start %x, end %x\n", i, vma_below_5->vm_start, vma_below_5->vm_end);
        }
        assert(vma_below_5 == NULL);
    }

    mm_destroy(mm);

    cprintf("check_vma_struct() succeeded!\n");
}
// 检查 [addr,addr+len) 是否覆盖在允许的 VMA 内，write 决定检查写或读权限。
// 例：范围跨越两个相邻 VMA 时逐段检查；中间有空洞或任一段权限不足就返回 0。
// VM_STACK 的最低一页不允许写；mm==NULL 时只检查范围是否落在内核地址区间。
// 本函数检查区域描述与权限，不逐一验证每个页表项是否已映射。
bool user_mem_check(struct mm_struct *mm, uintptr_t addr, size_t len, bool write)
{
    // ===== 1. 检查用户总范围，再逐 VMA 覆盖和验证权限 =====
    if (mm != NULL)
    {
        if (!USER_ACCESS(addr, addr + len))
        {
            return 0;
        }
        struct vma_struct *vma;
        uintptr_t start = addr, end = addr + len;
        while (start < end)
        {
            if ((vma = find_vma(mm, start)) == NULL || start < vma->vm_start)
            {
                return 0;
            }
            if (!(vma->vm_flags & ((write) ? VM_WRITE : VM_READ)))
            {
                return 0;
            }
            if (write && (vma->vm_flags & VM_STACK))
            {
                if (start < vma->vm_start + PGSIZE)
                { // check stack start & size
                    return 0;
                }
            }
            // 当前 VMA 已通过，推进到它的末尾；跨区域时下一轮继续检查。
            start = vma->vm_end;
        }
        return 1;
    }
    // ===== 2. 内核线程无用户 mm 时，检查内核地址范围 =====
    return KERN_ACCESS(addr, addr + len);
}
