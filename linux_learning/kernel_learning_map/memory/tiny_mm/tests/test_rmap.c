#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../include/tmm.h"
#include "../include/pgtable.h"
#include "../include/vma.h"
#include "../include/rmap.h"
#include "test_runner.h"

#define TEST_START_PFN 0x100UL
#define TEST_NR_PAGES 64UL

/*
 * M5 测试清理：CHECK 失败时先销毁 child/parent，避免 VMA/页表/共享页泄漏。
 */
static struct mm_struct *g_mm;
static struct mm_struct *g_child;

#undef CHECK
#define CHECK(cond)                                                           \
	do {                                                                  \
		if (!(cond)) {                                                \
			fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__,       \
				__LINE__, #cond);                              \
			if (g_child) {                                         \
				mm_destroy(g_child);                           \
				g_child = NULL;                               \
			}                                                     \
			if (g_mm) {                                            \
				mm_destroy(g_mm);                              \
				g_mm = NULL;                                   \
			}                                                     \
			pmm_exit();                                            \
			return 1;                                              \
		}                                                             \
	} while (0)

struct rmap_collect_ctx {
	unsigned int count;
	unsigned long vaddr[4];
};

static bool rmap_collect(struct page *page, struct vm_area_struct *vma,
			 unsigned long addr, void *arg)
{
	struct rmap_collect_ctx *ctx = arg;

	(void)page;
	(void)vma;
	if (ctx->count < 4)
		ctx->vaddr[ctx->count] = addr;
	ctx->count++;
	return true;	/* Linux 5.15：true 表示继续遍历 */
}

static int test_init(void)
{
	struct mm_struct *mm;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	mm = mm_create();
	g_mm = mm;
	CHECK(mm != NULL);
	CHECK(mm->mm_users == 1);
	CHECK(mm->mm_count == 1);

	mm_destroy(mm);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_page_fields(void)
{
	struct page *page;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	page = pmm_alloc_pages(0);
	CHECK(page != NULL);
	CHECK(page->data == NULL);
	CHECK(page_mapcount(page) == 0);
	CHECK(!page_mapped(page));
	CHECK(page->mapping == NULL);
	CHECK(!PageAnon(page));
	CHECK(page->index == 0);
	CHECK(page_address(page) == NULL);

	CHECK(pmm_free_pages(page, 0) == 0);
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_vma_address(void)
{
	struct page page = { 0 };
	struct vm_area_struct vma = { 0 };

	page.index = 5;
	vma.vm_start = 0x400000UL;
	vma.vm_end = 0x404000UL;
	vma.vm_pgoff = 2;

	CHECK(vma_address(&page, &vma) == 0x403000UL);

	page.index = 1;		/* page->index < vm_pgoff */
	CHECK(vma_address(&page, &vma) == (unsigned long)-EFAULT);

	page.index = 10;	/* 越界 */
	CHECK(vma_address(&page, &vma) == (unsigned long)-EFAULT);

	return 0;
}

static int test_fork_shared(void)
{
	struct mm_struct *parent;
	struct mm_struct *child;
	struct page *page;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	parent = mm_create();
	g_mm = parent;
	CHECK(parent != NULL);
	CHECK(mm_mmap(parent, 0x400000UL, PAGE_SIZE,
		      VM_READ | VM_WRITE) == 0);
	page = mm_access(parent, 0x400000UL, MM_ACCESS_READ);
	CHECK(page != NULL);

	child = dup_mm(parent);
	g_child = child;
	CHECK(child != NULL);
	CHECK(page->refcount == 2);
	CHECK(page_mapcount(page) == 2);
	CHECK(mm_translate(child, 0x400000UL, MM_ACCESS_READ) == page);

	mm_destroy(child);
	g_child = NULL;
	mm_destroy(parent);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_rmap_walk(void)
{
	struct mm_struct *parent;
	struct mm_struct *child;
	struct page *page;
	struct rmap_collect_ctx ctx = { 0 };
	struct rmap_walk_control rwc = {
		.arg = &ctx,
		.rmap_one = rmap_collect,
	};

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	parent = mm_create();
	g_mm = parent;
	CHECK(parent != NULL);
	CHECK(mm_mmap(parent, 0x400000UL, PAGE_SIZE,
		      VM_READ | VM_WRITE) == 0);
	page = mm_access(parent, 0x400000UL, MM_ACCESS_READ);
	CHECK(page != NULL);

	child = dup_mm(parent);
	g_child = child;
	CHECK(child != NULL);

	rmap_walk(page, &rwc);
	CHECK(ctx.count == 2);
	CHECK(ctx.vaddr[0] == 0x400000UL);
	CHECK(ctx.vaddr[1] == 0x400000UL);

	mm_destroy(child);
	g_child = NULL;
	mm_destroy(parent);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_cow(void)
{
	struct mm_struct *parent;
	struct mm_struct *child;
	struct page *page;
	struct page *child_page;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	parent = mm_create();
	g_mm = parent;
	CHECK(parent != NULL);
	CHECK(mm_mmap(parent, 0x400000UL, PAGE_SIZE,
		      VM_READ | VM_WRITE) == 0);
	page = mm_access(parent, 0x400000UL, MM_ACCESS_READ);
	CHECK(page != NULL);
	CHECK(page_address(page) != NULL);
	strcpy((char *)page_address(page), "parent");

	child = dup_mm(parent);
	g_child = child;
	CHECK(child != NULL);

	child_page = mm_access(child, 0x400000UL, MM_ACCESS_WRITE);
	CHECK(child_page != NULL);
	CHECK(child_page != page);
	CHECK(strcmp((char *)page_address(page), "parent") == 0);
	CHECK(strcmp((char *)page_address(child_page), "parent") == 0);

	strcpy((char *)page_address(child_page), "child");
	CHECK(strcmp((char *)page_address(page), "parent") == 0);
	CHECK(strcmp((char *)page_address(child_page), "child") == 0);
	CHECK(page->refcount == 1);
	CHECK(child_page->refcount == 1);

	mm_destroy(child);
	g_child = NULL;
	mm_destroy(parent);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_shared_munmap(void)
{
	struct mm_struct *parent;
	struct mm_struct *child;
	struct page *page;
	unsigned long before;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	before = pmm_free_count();
	parent = mm_create();
	g_mm = parent;
	CHECK(parent != NULL);
	CHECK(mm_mmap(parent, 0x400000UL, PAGE_SIZE,
		      VM_READ | VM_WRITE) == 0);
	page = mm_access(parent, 0x400000UL, MM_ACCESS_READ);
	CHECK(page != NULL);

	child = dup_mm(parent);
	g_child = child;
	CHECK(child != NULL);
	CHECK(page->refcount == 2);

	/* 子进程 unmap：父进程仍然映射，页不能被释放。 */
	CHECK(mm_munmap(child, 0x400000UL, PAGE_SIZE) == 0);
	CHECK(page->refcount == 1);
	CHECK(mm_translate(child, 0x400000UL, MM_ACCESS_READ) == NULL);
	CHECK(mm_translate(parent, 0x400000UL, MM_ACCESS_READ) == page);

	/* 父进程最后 unmap，页才回到 pmm。 */
	CHECK(mm_munmap(parent, 0x400000UL, PAGE_SIZE) == 0);
	CHECK(pmm_free_count() == before - 2);	/* PGD + PTE 仍保留到 mm_destroy */

	mm_destroy(child);
	g_child = NULL;
	mm_destroy(parent);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_mapcount(void)
{
	struct mm_struct *parent;
	struct mm_struct *child;
	struct page *page;
	struct page *child_page;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	parent = mm_create();
	g_mm = parent;
	CHECK(parent != NULL);
	CHECK(mm_mmap(parent, 0x400000UL, PAGE_SIZE,
		      VM_READ | VM_WRITE) == 0);
	page = mm_access(parent, 0x400000UL, MM_ACCESS_READ);
	CHECK(page != NULL);
	CHECK(page_mapcount(page) == 1);

	child = dup_mm(parent);
	g_child = child;
	CHECK(child != NULL);
	CHECK(page_mapcount(page) == 2);

	child_page = mm_access(child, 0x400000UL, MM_ACCESS_WRITE);
	CHECK(child_page != NULL);
	CHECK(child_page != page);
	CHECK(page_mapcount(page) == 1);
	CHECK(page_mapcount(child_page) == 1);

	mm_destroy(child);
	g_child = NULL;
	mm_destroy(parent);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

static int test_mm_users(void)
{
	struct mm_struct *parent;
	struct mm_struct *child;

	CHECK(pmm_init(TEST_START_PFN, TEST_NR_PAGES) == 0);
	parent = mm_create();
	g_mm = parent;
	CHECK(parent != NULL);
	CHECK(parent->mm_users == 1);
	CHECK(parent->mm_count == 1);

	mmget(parent);
	CHECK(parent->mm_users == 2);
	mmput(parent);
	CHECK(parent->mm_users == 1);

	child = dup_mm(parent);
	g_child = child;
	CHECK(child != NULL);
	CHECK(child->mm_users == 1);
	CHECK(child->mm_count == 1);
	CHECK(parent->mm_users == 1);
	CHECK(parent->mm_count == 1);

	mm_destroy(child);
	g_child = NULL;
	mm_destroy(parent);
	g_mm = NULL;
	CHECK(pmm_free_count() == TEST_NR_PAGES);
	CHECK(pmm_check() == 0);
	return 0;
}

int main(void)
{
	int failures = 0;

	printf("tiny-mm / M5: rmap + COW + fork\n");
	printf("---------------------------------\n");

	failures += run_test("init", test_init);
	failures += run_test("page fields", test_page_fields);
	failures += run_test("vma address", test_vma_address);
	failures += run_test("fork shared", test_fork_shared);
	failures += run_test("rmap walk", test_rmap_walk);
	failures += run_test("cow", test_cow);
	failures += run_test("shared munmap", test_shared_munmap);
	failures += run_test("mapcount", test_mapcount);
	failures += run_test("mm users", test_mm_users);

	printf("---------------------------------\n");
	if (failures) {
		printf("%d test(s) failed\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
