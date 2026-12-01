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
 * 已完成的脚手架部分：
 *   - 数据结构与 API 声明（include/rmap.h）；
 *   - vma_address() 的公式实现。
 *
 * TODO(M5):
 *   - rmap_walk()：遍历 page->mapping->vma_list，按 vma_address 找到映射地址；
 *   - mm_fork()：复制 VMA/PTE，共享页 refcount++/mapcount++，PTE 改为只读；
 *   - mm_cow()：refcount > 1 时复制数据页，更新 PTE 和计数；
 *   - mm_access() 写缺页接入 COW；
 *   - mm_destroy()/mm_munmap() 里按 mapcount 释放共享页。
 */

unsigned long vma_address(const struct page *page,
			  const struct vm_area_struct *vma)
{
	if (!page || !vma || page->index < vma->vm_pgoff)
		return 0;

	return vma->vm_start +
	       ((page->index - vma->vm_pgoff) << PAGE_SHIFT);
}

int rmap_walk(struct page *page, struct rmap_entry *entries,
	      unsigned int max_entries)
{
	(void)page;
	(void)entries;
	(void)max_entries;

	/* 留空：M5 的实现练习。 */
	return 0;
}

struct mm_struct *mm_fork(struct mm_struct *parent)
{
	(void)parent;

	/* 留空：M5 的实现练习。 */
	return NULL;
}

int mm_cow(struct mm_struct *mm, unsigned long vaddr)
{
	(void)mm;
	(void)vaddr;

	/* 留空：M5 的实现练习。 */
	return -ENOSYS;
}
