#include "vma.h"
#include "pgtable.h"
#include "tmm.h"
#include "rmap.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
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
	struct vm_area_struct *vma;

	if (!mm)
		return NULL;

	// Linux 语义：第一个 vm_end > addr，不保证包含 addr
	for (vma = mm->vma_list; vma; vma = vma->vm_next) {
		if (vma->vm_end > addr)
			return vma;
	}

	return NULL;
}

int mm_mmap(struct mm_struct *mm, unsigned long addr, unsigned long len,
	    unsigned int prot)
{
	struct vm_area_struct *scan;
	struct vm_area_struct *vma;

	if (!mm || len == 0)
		return -EINVAL;

	if ((addr & (PAGE_SIZE - 1)) != 0 ||
	    (len & (PAGE_SIZE - 1)) != 0)
		return -EINVAL;

	if (addr >= VADDR_LIMIT || len > VADDR_LIMIT - addr)
		return -EINVAL;

	// 与任何现有 VMA 重叠都拒绝
	for (scan = mm->vma_list; scan; scan = scan->vm_next) {
		if (addr < scan->vm_end && scan->vm_start < addr + len)
			return -EEXIST;
	}

	vma = (struct vm_area_struct *)calloc(1, sizeof(struct vm_area_struct));
	if (!vma)
		return -ENOMEM;

	if (anon_vma_prepare(vma) != 0)
	{
		free(vma);
		return -ENOMEM;
	}

	vma->vm_start = addr;
	vma->vm_end = addr + len;
	vma->vm_flags = prot;
	vma->vm_mm = mm;

	struct vm_area_struct *vma_list = mm->vma_list;
	struct vm_area_struct *prev = NULL;
	if (!vma_list)
	{
		mm->vma_list = vma;
		return 0;
	}

	while (vma_list) {
		// VMA的起始地址大于addr+len，直接插入到当前VMA之前
		if (vma_list->vm_start >= addr + len)
		{
			if (vma_list->vm_start == addr + len &&
			    vma_list->vm_flags == vma->vm_flags)
			{
				// 与右相邻的VMA合并
				vma_list->vm_start = vma->vm_start;
				unlink_anon_vmas(vma);
				free(vma);
			}
			else
			{
				vma->vm_next = vma_list;
				if (prev)
					prev->vm_next = vma;
				else
					mm->vma_list = vma;
			}
			return 0;
		}
		// VMA的结束地址小于addr，直接插入到当前VMA之后
		if (vma_list->vm_end <= addr)
		{
			// 检查左相邻的链表是否可以合并
			if (vma_list->vm_flags == vma->vm_flags && vma_list->vm_end == vma->vm_start)
			{
				vma_list->vm_end = vma->vm_end;
				unlink_anon_vmas(vma);
				free(vma);
			}
			else
			{
				// 检查右相邻的链表是否可以合并
				struct vm_area_struct *next_vma = vma_list->vm_next;
				if (next_vma)
				{
					if (next_vma->vm_flags == vma->vm_flags && next_vma->vm_start == vma->vm_end)
					{
						next_vma->vm_start = vma->vm_start;
						unlink_anon_vmas(vma);
						free(vma);
					}
					else
					{
						vma->vm_next = next_vma;
						vma_list->vm_next = vma;
					}
				}
				else
					vma_list->vm_next = vma;
			}
			return 0;
		}
		// 遍历下一个VMA节点
		prev = vma_list;
		vma_list = vma_list->vm_next;
	}

	// 没有找到插入位置（通常是区间重叠），避免泄露新分配的 VMA
	free(vma);
	return -EEXIST;
}

int mm_munmap(struct mm_struct *mm, unsigned long addr, unsigned long len)
{
	struct vm_area_struct *vma;
	unsigned long end;
	bool found = false;

	if (!mm || len == 0)
		return -EINVAL;

	if ((addr & (PAGE_SIZE - 1)) != 0 ||
	    (len & (PAGE_SIZE - 1)) != 0)
		return -EINVAL;

	if (addr >= VADDR_LIMIT || len > VADDR_LIMIT - addr)
		return -EINVAL;

	end = addr + len;
	vma = mm->vma_list;

	while (vma) {
		struct vm_area_struct *next = vma->vm_next;
		unsigned long start;
		unsigned long stop;
		unsigned long vaddr;

		if (vma->vm_end <= addr || vma->vm_start >= end) {
			vma = next;
			continue;
		}

		found = true;
		start = vma->vm_start > addr ? vma->vm_start : addr;
		stop = vma->vm_end < end ? vma->vm_end : end;

		// 先清 PTE，再归还数据页
		for (vaddr = start; vaddr < stop; vaddr += PAGE_SIZE) {
			struct page *page = mm_translate(mm, vaddr, 0);

			if (!page)
				continue;

			mm_unmap(mm, vaddr);
			pmm_free_pages(page, 0);
		}

		if (vma->vm_start >= addr && vma->vm_end <= end) {
			// 整个 VMA 都在 unmap 范围内：从链表删除
			struct vm_area_struct *prev = mm->vma_list;

			if (prev == vma)
				mm->vma_list = vma->vm_next;
			else {
				while (prev && prev->vm_next != vma)
					prev = prev->vm_next;
				if (prev)
					prev->vm_next = vma->vm_next;
			}
			unlink_anon_vmas(vma);
			free(vma);
		} else if (vma->vm_start < addr && vma->vm_end > end) {
			// 中间挖洞：保留左侧，右侧新建 VMA
			struct vm_area_struct *new_vma =
				(struct vm_area_struct *)calloc(1, sizeof(struct vm_area_struct));

			if (!new_vma)
				return -ENOMEM;
			anon_vma_link(new_vma, vma->anon_vma);

			new_vma->vm_start = end;
			new_vma->vm_end = vma->vm_end;
			new_vma->vm_flags = vma->vm_flags;
			new_vma->vm_mm = mm;
			new_vma->vm_next = vma->vm_next;
			vma->vm_end = addr;
			vma->vm_next = new_vma;
			next = new_vma->vm_next;
		} else if (vma->vm_start < addr) {
			// 只裁掉右侧
			vma->vm_end = addr;
		} else {
			// 只裁掉左侧
			vma->vm_start = end;
		}

		vma = next;
	}

	return found ? 0 : -ENOENT;
}

int mm_mprotect(struct mm_struct *mm, unsigned long addr, unsigned long len,
		unsigned int prot)
{
	struct vm_area_struct *vma;
	struct vm_area_struct *prev = NULL;
	struct vm_area_struct *next;
	struct vm_area_struct *iter;
	unsigned long end;
	unsigned long vaddr;

	if (!mm || len == 0)
		return -EINVAL;

	if ((addr & (PAGE_SIZE - 1)) != 0 ||
	    (len & (PAGE_SIZE - 1)) != 0)
		return -EINVAL;

	if (addr >= VADDR_LIMIT || len > VADDR_LIMIT - addr)
		return -EINVAL;

	end = addr + len;

	vma = find_vma(mm, addr);
	if (!vma || addr < vma->vm_start || addr >= vma->vm_end)
		return -ENOENT;

	// M4 只支持范围落在一个 VMA 内
	if (end > vma->vm_end)
		return -EINVAL;

	for (iter = mm->vma_list; iter && iter != vma; iter = iter->vm_next)
		prev = iter;

	// 左边界不在 VMA 起点：拆出左侧
	if (addr > vma->vm_start) {
		struct vm_area_struct *left =
			(struct vm_area_struct *)calloc(1, sizeof(struct vm_area_struct));

		if (!left)
			return -ENOMEM;
		anon_vma_link(left, vma->anon_vma);

		*left = *vma;
		left->vm_end = addr;
		left->vm_next = vma;

		if (prev)
			prev->vm_next = left;
		else
			mm->vma_list = left;

		vma->vm_start = addr;
		prev = left;
	}

	// 右边界不在 VMA 终点：拆出右侧
	if (end < vma->vm_end) {
		struct vm_area_struct *right =
			(struct vm_area_struct *)calloc(1, sizeof(struct vm_area_struct));

		if (!right)
			return -ENOMEM;

		anon_vma_link(right, vma->anon_vma);

		right->vm_mm = mm;
		right->vm_start = end;
		right->vm_end = vma->vm_end;
		right->vm_flags = vma->vm_flags;
		right->vm_pgoff = vma->vm_pgoff;
		right->vm_next = vma->vm_next;

		vma->vm_end = end;
		vma->vm_next = right;
	}

	vma->vm_flags = prot;

	// 同步已映射 PTE 的权限；没有 PTE 的页等缺页时再按 VMA 建
	for (vaddr = addr; vaddr < end; vaddr += PAGE_SIZE)
		mm_protect(mm, vaddr, prot);

	// 与左邻居合并
	if (prev && prev->vm_end == vma->vm_start &&
	    prev->vm_flags == vma->vm_flags) {
		prev->vm_end = vma->vm_end;
		prev->vm_next = vma->vm_next;
		unlink_anon_vmas(vma);
		free(vma);
		vma = prev;
	}

	// 与右邻居合并
	next = vma->vm_next;
	if (next && vma->vm_end == next->vm_start &&
	    vma->vm_flags == next->vm_flags) {
		vma->vm_end = next->vm_end;
		vma->vm_next = next->vm_next;
		unlink_anon_vmas(next);
		free(next);
	}

	return 0;
}

struct page *mm_access(struct mm_struct *mm, unsigned long addr,
		       unsigned int access)
{
	struct vm_area_struct *vma = find_vma(mm, addr);
	struct page *page;

	if (!vma || addr < vma->vm_start || addr >= vma->vm_end)
		return NULL;

	if (access && !(vma->vm_flags & access))
		return NULL;

	// 软缺页：PTE 已在，按 PTE 权限返回
	page = mm_translate(mm, addr, 0);
	if (page)
		return mm_translate(mm, addr, access);

	// 硬缺页：分配匿名页
	page = pmm_alloc_pages(0);
	if (!page)
		return NULL;

	if (mm_map(mm, addr, page, vma->vm_flags))
	{
		pmm_free_pages(page, 0);
		return NULL;
	}

	// 这个匿名页归 mm 所有，mm_destroy() 负责回收
	mm->owns_anon_pages = true;

	return page;
}
