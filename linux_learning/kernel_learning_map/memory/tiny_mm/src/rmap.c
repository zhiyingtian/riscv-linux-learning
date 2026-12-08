#include "rmap.h"
#include "pgtable.h"
#include "tmm.h"
#include "vma.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/*
 * tiny-mm / M5: rmap + COW + fork
 *
 * API 命名对齐 Linux 5.15：
 *   - vma_address / rmap_walk + rmap_walk_control；
 *   - page_add_anon_rmap / page_add_new_anon_rmap / page_remove_rmap /
 *     page_dup_rmap；
 *   - dup_mm / do_wp_page。
 *
 * 已完成：
 *   - vma_address() 公式；
 *   - put_page() 的最小引用计数实现（修正 pcp refcount 契约）。
 *
 * TODO(M5):
 *   - anon_vma_prepare() / __anon_vma_prepare() / anon_vma_link() /
 *     unlink_anon_vmas()：anon_vma 生命周期；
 *   - rmap_walk()：遍历 page->mapping->vma_list，按 vma_address 找到映射地址；
 *   - page_*_rmap()：维护 mapcount/refcount；
 *   - dup_mm()：复制 VMA/PTE，共享页 refcount++/mapcount++，PTE 改为只读；
 *   - do_wp_page()：refcount > 1 时复制数据页，更新 PTE 和计数；
 *   - mm_access() 写缺页接入 do_wp_page；
 *   - mm_destroy()/mm_munmap() 里按 mapcount 释放共享页。
 */

unsigned long vma_address(struct page *page, struct vm_area_struct *vma)
{
	unsigned long address;

	if (!page || !vma)
		return (unsigned long)-EFAULT;

	if (page->index < vma->vm_pgoff)
		return (unsigned long)-EFAULT;

	address = vma->vm_start +
		  ((page->index - vma->vm_pgoff) << PAGE_SHIFT);

	/* 和 Linux 5.15 一样，越界返回 -EFAULT。 */
	if (address < vma->vm_start || address >= vma->vm_end)
		return (unsigned long)-EFAULT;

	return address;
}

/*
 * TODO(M5): anon_vma 生命周期。
 *
 * Linux 5.15 的 anon_vma_prepare() 在头文件里做 fast path，
 * 真正分配 anon_vma 的逻辑放在 __anon_vma_prepare()。
 *
 * 你需要实现：
 *   - __anon_vma_prepare(): 分配 anon_vma、refcount=1、把 VMA 挂上去；
 *   - anon_vma_link(): 挂到已有 anon_vma 并增加引用；
 *   - unlink_anon_vmas(): 从链表摘除 VMA、减少引用，
 *     最后一个引用消失时释放 anon_vma。
 */
int __anon_vma_prepare(struct vm_area_struct *vma)
{
	if (!vma)
		return -EINVAL;

	if (vma->anon_vma != NULL)
		return 0;

	struct anon_vma *anon_vma = (struct anon_vma *)calloc(1, sizeof(struct anon_vma));
	if (!anon_vma)
		return -ENOMEM;

	anon_vma->refcount = 1;
	anon_vma->vma_list = vma;
	vma->anon_vma = anon_vma;
	vma->vm_anon_next = NULL;

	return 0;
}

// 把VMA挂到已有的anon_vma上，并增加引用计数。
void anon_vma_link(struct vm_area_struct *vma, struct anon_vma *anon_vma)
{
	if (!vma || !anon_vma)
		return;

	vma->anon_vma = anon_vma;
	vma->vm_anon_next = anon_vma->vma_list;
	anon_vma->vma_list = vma;
	anon_vma->refcount++;
}


// 从anon_vma链表中摘除VMA，并减少引用计数。
// 最后一个引用消失时，释放anon_vma。
void unlink_anon_vmas(struct vm_area_struct *vma)
{
	if (!vma || !vma->anon_vma)
		return;

	struct anon_vma *anon_vma = vma->anon_vma;
	struct vm_area_struct **prev = &anon_vma->vma_list;
	struct vm_area_struct *cur = anon_vma->vma_list;

	while (cur)
	{
		if (cur == vma)
		{
			*prev = cur->vm_anon_next;
			vma->anon_vma = NULL;
			vma->vm_anon_next = NULL;
			anon_vma->refcount--;
			if (anon_vma->refcount == 0)
				free(anon_vma);
			return;
		}
		prev = &cur->vm_anon_next;
		cur = cur->vm_anon_next;
	}
}

void rmap_walk(struct page *page, struct rmap_walk_control *rwc)
{
	(void)page;
	(void)rwc;

	/* 留空：M5 的实现练习。 */
}

void page_add_anon_rmap(struct page *page, struct vm_area_struct *vma,
			unsigned long address, bool compound)
{
	(void)page;
	(void)vma;
	(void)address;
	(void)compound;

	/* 留空：M5 的实现练习。 */
}

void page_add_new_anon_rmap(struct page *page, struct vm_area_struct *vma,
			    unsigned long address, bool compound)
{
	page_add_anon_rmap(page, vma, address, compound);
}

void page_remove_rmap(struct page *page, bool compound)
{
	(void)page;
	(void)compound;

	/* 留空：M5 的实现练习。 */
}

void page_dup_rmap(struct page *page, bool compound)
{
	(void)page;
	(void)compound;

	/* 留空：M5 的实现练习。 */
}

int anon_vma_fork(struct vm_area_struct *vma, struct vm_area_struct *pvma)
{
	(void)vma;
	(void)pvma;

	/* 留空：M5 的实现练习。 */
	return -ENOSYS;
}

void mmput(struct mm_struct *mm)
{
	if (!mm)
		return;

	if (mm->mm_users > 0)
		mm->mm_users--;

	if (mm->mm_users == 0)
		mmdrop(mm);
}

void mmdrop(struct mm_struct *mm)
{
	if (!mm)
		return;

	if (mm->mm_count > 0)
		mm->mm_count--;

	if (mm->mm_count == 0)
		mm_destroy(mm);
}

struct mm_struct *dup_mm(struct mm_struct *oldmm)
{
	(void)oldmm;

	/* 留空：M5 的实现练习。 */
	return NULL;
}

int do_wp_page(struct vm_fault *vmf)
{
	(void)vmf;

	/* 留空：M5 的实现练习。 */
	return -ENOSYS;
}

/*
 * Linux 的 put_page()：最后一个引用消失时归还页。
 * M5 只处理匿名数据页；页表页仍由 pgtable_free_page() 释放。
 */
void put_page(struct page *page)
{
	if (!page || page->refcount <= 0)
		return;

	/* 还有别的引用：只减引用计数。 */
	if (page->refcount > 1) {
		page->refcount--;
		return;
	}

	/*
	 * 最后一个引用。pmm_free_pages()/pcp_free_pages() 要求页处于
	 * PAGE_ALLOCATED 且 refcount == 1，所以归还前不能减到 0。
	 */
	if (page->data) {
		free(page->data);
		page->data = NULL;
	}
	page->mapcount = 0;
	page->mapping = NULL;
	page->index = 0;
	pmm_free_pages(page, 0);
}
