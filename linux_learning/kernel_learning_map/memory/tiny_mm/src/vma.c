#include "vma.h"
#include "pgtable.h"
#include "tmm.h"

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
	struct vm_area_struct *vma = mm->vma_list;

	// 空VMA链表
	if (!vma)
		return NULL;

	while (vma) {
		if (vma->vm_start <= addr && addr < vma->vm_end)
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
	if ((addr & (PAGE_SIZE - 1)) != 0 || addr + len > VADDR_LIMIT)
		return -ENOSYS;
	// 待unmap的地址空间长度也应该为page对齐
	if ((len & (PAGE_SIZE - 1)) != 0)
		return -ENOSYS;

	struct vm_area_struct *vma = find_vma(mm, addr);

	// 如果VMA不存在，直接返回ENOENT错误
	if (!vma)
		return -ENOENT;

	if (vma->vm_start == addr && vma->vm_end == addr + len)
	{
		// 完全匹配的VMA，直接删除
		if (mm->vma_list == vma)
			mm->vma_list = vma->vm_next;
		else {
			struct vm_area_struct *prev = mm->vma_list;
			while (prev && prev->vm_next != vma)
				prev = prev->vm_next;
			if (prev)
				prev->vm_next = vma->vm_next;
		}
		free(vma);
	}
	else
	{
		// 检查是收缩还是拆分

		// 如果VMA的起始地址等于addr且结束地址大于addr+len，或者VMA的起始地址小于addr且结束地址等于addr+len，则需要收缩VMA
		// 反之，[addr, addr+len)在VMA的中间，需要拆分VMA，前段VMA收缩的end为addr，后段VMA新申请一块区域且start为addr+len, end为原vma->vm_end
		if ((vma->vm_start == addr && addr + len < vma->vm_end))
			vma->vm_start = addr + len;
		else if (vma->vm_start < addr && addr + len == vma->vm_end)
			vma->vm_end = addr;
		else
		{
			struct vm_area_struct *new_vma = (struct vm_area_struct *)calloc(1, sizeof(struct vm_area_struct));
			new_vma->vm_start = addr + len;
			new_vma->vm_end = vma->vm_end;
			new_vma->vm_flags = vma->vm_flags;
			new_vma->vm_mm = mm;
			new_vma->vm_next = vma->vm_next;
			vma->vm_end = addr;
			vma->vm_next = new_vma;
		}
	}

	// free page
	struct page *page;
	for (unsigned long i = 0; i < len / PAGE_SIZE; i++) {
		page = mm_translate(mm, addr + i * PAGE_SIZE, 0);
		if (page)
			pmm_free_pages(page, 0);
	}

	return 0;
}

int mm_mprotect(struct mm_struct *mm, unsigned long addr, unsigned long len,
		unsigned int prot)
{
	if ((addr & (PAGE_SIZE - 1)) != 0 || addr + len > VADDR_LIMIT)
		return -ENOSYS;
	// 地址空间长度也应该为page对齐
	if ((len & (PAGE_SIZE - 1)) != 0)
		return -ENOSYS;

	struct vm_area_struct *vma = find_vma(mm, addr);
	if (!vma)
		return -ENOENT;

	vma->vm_flags = prot;

	// 检查是否和相邻的vma flag一致，一致的需要合并
	struct vm_area_struct *vma_list = mm->vma_list;
	while (vma_list) {
		if (vma_list != vma && vma_list->vm_end == vma->vm_start && 
			vma_list->vm_flags == vma->vm_flags) {
			vma_list->vm_end = vma->vm_end;
			// 删除vma
			struct vm_area_struct *prev = mm->vma_list;
			if (prev == vma) {
				mm->vma_list = vma->vm_next;
			} else {
				while (prev && prev->vm_next != vma)
					prev = prev->vm_next;
				if (prev)
					prev->vm_next = vma->vm_next;
			}
			free(vma);
			vma = vma_list;
		}
		vma_list = vma_list->vm_next;
	}

	// 调整VMA所映射地址的PTE权限flag
	for (unsigned long vaddr = addr; vaddr < addr + len; vaddr += PAGE_SIZE)
		mm_protect(mm, vaddr, prot);

	return 0;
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
