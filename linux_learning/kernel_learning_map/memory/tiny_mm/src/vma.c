#include "vma.h"
#include "pgtable.h"
#include "tmm.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>

/*
 * tiny-mm / M4: VMA + 缺页
 *
 * 已完成的脚手架部分：
 *   - 数据结构与 API 声明（include/vma.h）。
 *
 * M4:
 *   - find_vma()：在有序链表上找第一个 vm_end > addr；
 *   - mm_mmap()：对齐/溢出检查、VMA 建立、相邻 VMA 合并、重叠检查；
 *   - mm_access()：find_vma → 权限检查 → 缺页分配匿名页并写 PTE；
 *   - mm_munmap()：清 PTE、归还匿名页、拆分/删除 VMA；
 *   - mm_mprotect()：改 VMA 权限并同步已映射的 PTE。
 *
 * 注意：mm_access() 缺页分配的匿名页归 mm 所有，因此 mm_destroy()
 * 除了释放页表页，还要释放这些匿名页（对应 M3 的“数据页属于调用者”的改变）。
 */

struct vm_area_struct *find_vma(struct mm_struct *mm, unsigned long addr)
{
	struct vm_area_struct *vma = mm->vma_list;

	// 空VMA链表
	if (!vma)
		return NULL;

	while (vma) {
		if (vma->vm_end > addr)
			return vma;
		// 遍历下一个VMA节点
		vma = vma->vm_next;
	}

	return NULL;
}

int mm_mmap(struct mm_struct *mm, unsigned long addr, unsigned long len,
	    unsigned int prot)
{
	if ((addr & (PAGE_SIZE - 1)) != 0 || addr + len > VADDR_LIMIT)
		return -ENOSYS;
	// 申请的地址空间长度也应该为page对齐
	if ((len & (PAGE_SIZE - 1)) != 0)
		return -ENOSYS;


	if (find_vma(mm, addr))
		return -EEXIST;

	struct vm_area_struct *vma = (struct vm_area_struct *)calloc(1, sizeof(struct vm_area_struct));
	vma->vm_start = addr;
	vma->vm_end = addr + len;
	vma->vm_flags = prot;
	vma->vm_mm = mm;

	struct vm_area_struct *vma_list = mm->vma_list;
	if (!vma_list)
	{
		mm->vma_list = vma;
		return 0;
	}

	while (vma_list) {
		if (vma_list->vm_end < addr)
		{
			// 检查左相邻的链表是否可以合并
			if (vma_list->vm_flags == vma->vm_flags && vma_list->vm_end == vma->vm_start)
				vma_list->vm_end = vma->vm_end;
			else
			{
				// 检查右相邻的链表是否可以合并
				if (vma_list->vm_next->vm_flags == vma->vm_flags && vma_list->vm_next->vm_start == vma->vm_end)
				{
					vma->vm_end = vma_list->vm_next->vm_end;
					vma->vm_next = vma_list->vm_next->vm_next;

				}
				else
					vma->vm_next = vma_list->vm_next;
				vma_list->vm_next = vma;
			}
			break;
		}
		// 遍历下一个VMA节点
		vma_list = vma_list->vm_next;
	}

	mm->vma_list = vma_list;

	return 0;
}

int mm_munmap(struct mm_struct *mm, unsigned long addr, unsigned long len)
{
	(void)mm;
	(void)addr;
	(void)len;

	/* 留空：M4 的实现练习。 */
	return -ENOSYS;
}

int mm_mprotect(struct mm_struct *mm, unsigned long addr, unsigned long len,
		unsigned int prot)
{
	(void)mm;
	(void)addr;
	(void)len;
	(void)prot;

	/* 留空：M4 的实现练习。 */
	return -ENOSYS;
}

struct page *mm_access(struct mm_struct *mm, unsigned long addr,
		       unsigned int access)
{
	struct vm_area_struct *vma = find_vma(mm, addr);
	if (!vma)
		return NULL;

	if (!(vma->vm_flags & access))
		return NULL;

	struct page *page = mm_translate(mm,addr, access);
	if (page)
		return page;

	page = pmm_alloc_pages(0);
	if (!page)
		return NULL;

	// 获取到page，如果VMA不存在的话就开辟VMA空间

	if (mm_map(mm, addr, page, vma->vm_flags))
	{
		pmm_free_pages(page, 0);
		return NULL;
	}

	return page;
}
