#include <pmm.h>
#include <list.h>
#include <string.h>
#include <default_pmm.h>

//lab2 请补充你在lab2中的代码

free_area_t free_area;

#define free_list (free_area.free_list)
#define nr_free (free_area.nr_free)

// 按物理地址升序把一个空闲块插入 free_list。
// 调用前块首的 property 与 PG_property 位必须已经设置好。
// 覆盖四种情形：空表、小于所有块、位于两块之间、大于所有块。
static void
default_insert_free_block(struct Page *base)
{
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *page = le2page(le, page_link);
        if (base < page)
        {
            // Case 2/3: 插入到第一个地址更大的空闲块之前
            list_add_before(le, &(base->page_link));
            return;
        }
    }
    // Case 1/4: 空表或 base 大于所有空闲块，追加到表尾
    list_add_before(&free_list, &(base->page_link));
}

static void
default_init(void)
{
    list_init(&free_list);
    nr_free = 0;
}

static void
default_init_memmap(struct Page *base, size_t n)
{
    assert(n > 0);
    struct Page *p = base;
    for (; p != base + n; p++)
    {
        // 调用方应先把整段内存置为 Reserved；这里同时防止重复登记
        assert(PageReserved(p));
        p->flags = 0;
        p->property = 0;
        set_page_ref(p, 0);
    }
    // 只有块首记录块大小并置 PG_property 位
    base->property = n;
    SetPageProperty(base);
    nr_free += n;
    default_insert_free_block(base);
}

static struct Page *
default_alloc_pages(size_t n)
{
    assert(n > 0);
    if (n > nr_free)
    {
        return NULL;
    }

    // first-fit: 取链表中第一个足够大的空闲块
    struct Page *page = NULL;
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *p = le2page(le, page_link);
        if (p->property >= n)
        {
            page = p;
            break;
        }
    }
    if (page == NULL)
    {
        return NULL;
    }

    // 必须先记下前驱：list_del 之后 page_link 即失效
    list_entry_t *prev = list_prev(&(page->page_link));
    list_del(&(page->page_link));

    if (page->property > n)
    {
        // 切走块首 n 页，剩余部分作为新块插回原位置
        struct Page *rest = page + n;
        rest->property = page->property - n;
        SetPageProperty(rest);
        list_add(prev, &(rest->page_link));
    }

    nr_free -= n;
    // 被返回的块首已不是空闲块头
    ClearPageProperty(page);
    return page;
}

static void
default_free_pages(struct Page *base, size_t n)
{
    assert(n > 0);
    struct Page *p = base;
    for (; p != base + n; p++)
    {
        // 防止双重释放 / 释放 Reserved 页破坏空闲链表
        assert(!PageReserved(p) && !PageProperty(p));
        p->flags = 0;
        p->property = 0;
        set_page_ref(p, 0);
    }

    base->property = n;
    SetPageProperty(base);
    nr_free += n;

    // 先按地址升序插入，再尝试与相邻空闲块合并
    default_insert_free_block(base);

    // Case 1/3: 与前一个空闲块合并
    list_entry_t *le = list_prev(&(base->page_link));
    if (le != &free_list)
    {
        struct Page *prev = le2page(le, page_link);
        if (prev + prev->property == base)
        {
            prev->property += base->property;
            ClearPageProperty(base);
            list_del(&(base->page_link));
            base = prev; // 当前块首更新为前块
        }
    }

    // Case 2/3: 与后一个空闲块合并；此处必须使用当前块首及其 property
    le = list_next(&(base->page_link));
    if (le != &free_list)
    {
        struct Page *next = le2page(le, page_link);
        if (base + base->property == next)
        {
            base->property += next->property;
            ClearPageProperty(next);
            list_del(&(next->page_link));
        }
    }
}

static size_t
default_nr_free_pages(void)
{
    // O(1) 直接返回计数，禁止遍历链表
    return nr_free;
}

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

// LAB2: below code is used to check the first fit allocation algorithm (your EXERCISE 1)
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

const struct pmm_manager default_pmm_manager = {
    .name = "default_pmm_manager",
    .init = default_init,
    .init_memmap = default_init_memmap,
    .alloc_pages = default_alloc_pages,
    .free_pages = default_free_pages,
    .nr_free_pages = default_nr_free_pages,
    .check = default_check,
};

