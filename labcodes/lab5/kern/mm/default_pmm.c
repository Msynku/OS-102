// 文件导读：First Fit 物理页分配器，由 pmm.c 经 pmm_manager 调用。
// 空闲块按物理页地址升序链接，只有块首页的 property 记录连续页数；
// 阅读 default_init_memmap → default_alloc_pages → default_free_pages。
#include <pmm.h>
#include <list.h>
#include <string.h>
#include <default_pmm.h>

//lab2 已恢复物理页分配器。
free_area_t free_area;
#define free_list (free_area.free_list)
#define nr_free (free_area.nr_free)

static void default_check(void);

// 初始化空闲链表和页数；此时还未登记任何可用物理内存。
static void default_init(void)
{
    list_init(&free_list);
    nr_free = 0;
}

// 把 [base,base+n) 的保留页初始化为空闲块，按地址插入链表并增加空闲页数。
static void default_init_memmap(struct Page *base, size_t n)
{
    assert(n > 0);
    for (struct Page *p = base; p < base + n; p++) {
        assert(PageReserved(p));
        p->flags = p->property = 0;
        set_page_ref(p, 0);
    }
    base->property = n;
    SetPageProperty(base);
    nr_free += n;
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list) {
        if (base < le2page(le, page_link)) {
            break;
        }
    }
    list_add_before(le, &base->page_link);
}

// 找到第一个至少有 n 页的空闲块，成功返回首页，失败返回 NULL。
// 例：空闲块依次为 4 页、7 页，申请 3 页时从第一块取 3 页，余下 1 页成新块。
static struct Page *default_alloc_pages(size_t n)
{
    // ===== 1. 检查总量并按地址顺序寻找第一个足够大的块 =====
    assert(n > 0);
    if (n > nr_free) return NULL;
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list) {
        struct Page *page = le2page(le, page_link);
        if (page->property < n) continue;
        // ===== 2. 多余页拆成新空闲块，移除原块并更新总空闲页数 =====
        if (page->property > n) {
            struct Page *rest = page + n;
            rest->property = page->property - n;
            SetPageProperty(rest);
            list_add(le, &rest->page_link);
        }
        list_del(le);
        ClearPageProperty(page);
        nr_free -= n;
        return page;
    }
    return NULL;
}

// 归还连续 n 页，按地址插回链表，然后与相邻的前块、后块合并。
// 例：原空闲块 [0,2)、[4,6)，释放 [2,4) 后依次合并为 [0,6)。
static void default_free_pages(struct Page *base, size_t n)
{
    // ===== 1. 清理页描述符并建立新的空闲块头 =====
    assert(n > 0);
    for (struct Page *p = base; p < base + n; p++) {
        assert(!PageReserved(p) && !PageProperty(p));
        p->flags = 0;
        set_page_ref(p, 0);
    }
    base->property = n;
    SetPageProperty(base);
    nr_free += n;
    // ===== 2. 按地址插入，再检查与相邻前后块是否连续 =====
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list) {
        if (base < le2page(le, page_link)) break;
    }
    list_add_before(le, &base->page_link);
    le = list_prev(&base->page_link);
    if (le != &free_list) {
        struct Page *prev = le2page(le, page_link);
        if (prev + prev->property == base) {
            prev->property += base->property;
            ClearPageProperty(base);
            list_del(&base->page_link);
            base = prev;
        }
    }
    le = list_next(&base->page_link);
    if (le != &free_list) {
        struct Page *next = le2page(le, page_link);
        if (base + base->property == next) {
            base->property += next->property;
            ClearPageProperty(next);
            list_del(&next->page_link);
        }
    }
}

// 返回空闲页总数，供 pmm.c 查询。
static size_t default_nr_free_pages(void) { return nr_free; }

const struct pmm_manager default_pmm_manager = {
    .name = "default_pmm_manager",
    .init = default_init,
    .init_memmap = default_init_memmap,
    .alloc_pages = default_alloc_pages,
    .free_pages = default_free_pages,
    .nr_free_pages = default_nr_free_pages,
    .check = default_check,
};

static void
basic_check(void)
{
    struct Page *p0, *p1, *p2;
    p0 = p1 = p2 = NULL;
    assert((p0 = alloc_page()) != NULL);
    assert((p1 = alloc_page()) != NULL);
    assert((p2 = alloc_page()) != NULL);

    assert(p0 != p1 && p0 != p2 && p1 != p2);
    assert(page_ref(p0) == 0 && page_ref(p1) == 0 && page_ref(p2) == 0);

    assert(page2pa(p0) < npage * PGSIZE);
    assert(page2pa(p1) < npage * PGSIZE);
    assert(page2pa(p2) < npage * PGSIZE);

    list_entry_t free_list_store = free_list;
    list_init(&free_list);
    assert(list_empty(&free_list));

    unsigned int nr_free_store = nr_free;
    nr_free = 0;

    assert(alloc_page() == NULL);

    free_page(p0);
    free_page(p1);
    free_page(p2);
    assert(nr_free == 3);

    assert((p0 = alloc_page()) != NULL);
    assert((p1 = alloc_page()) != NULL);
    assert((p2 = alloc_page()) != NULL);

    assert(alloc_page() == NULL);

    free_page(p0);
    assert(!list_empty(&free_list));

    struct Page *p;
    assert((p = alloc_page()) == p0);
    assert(alloc_page() == NULL);

    assert(nr_free == 0);
    free_list = free_list_store;
    nr_free = nr_free_store;

    free_page(p);
    free_page(p1);
    free_page(p2);
}

// below code is used to check the first fit allocation algorithm (your EXERCISE 1)
// NOTICE: You SHOULD NOT CHANGE basic_check, default_check functions!
static void
default_check(void)
{
    int count = 0, total = 0;
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *p = le2page(le, page_link);
        assert(PageProperty(p));
        count++, total += p->property;
    }
    assert(total == nr_free_pages());

    basic_check();

    struct Page *p0 = alloc_pages(5), *p1, *p2;
    assert(p0 != NULL);
    assert(!PageProperty(p0));

    list_entry_t free_list_store = free_list;
    list_init(&free_list);
    assert(list_empty(&free_list));
    assert(alloc_page() == NULL);

    unsigned int nr_free_store = nr_free;
    nr_free = 0;

    free_pages(p0 + 2, 3);
    assert(alloc_pages(4) == NULL);
    assert(PageProperty(p0 + 2) && p0[2].property == 3);
    assert((p1 = alloc_pages(3)) != NULL);
    assert(alloc_page() == NULL);
    assert(p0 + 2 == p1);

    p2 = p0 + 1;
    free_page(p0);
    free_pages(p1, 3);
    assert(PageProperty(p0) && p0->property == 1);
    assert(PageProperty(p1) && p1->property == 3);

    assert((p0 = alloc_page()) == p2 - 1);
    free_page(p0);
    assert((p0 = alloc_pages(2)) == p2 + 1);

    free_pages(p0, 2);
    free_page(p2);

    assert((p0 = alloc_pages(5)) != NULL);
    assert(alloc_page() == NULL);

    assert(nr_free == 0);
    nr_free = nr_free_store;

    free_list = free_list_store;
    free_pages(p0, 5);

    le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *p = le2page(le, page_link);
        count--, total -= p->property;
    }
    assert(count == 0);
    assert(total == 0);
}

