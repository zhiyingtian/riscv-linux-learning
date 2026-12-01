#ifndef TINY_MM_RMAP_H
#define TINY_MM_RMAP_H

#include <stdbool.h>
#include <stdint.h>

#include "vma.h"

/*
 * tiny-mm / M5: rmap + COW + fork
 *
 * M4 已经有 VMA → PTE → page 的正向映射；M5 要反过来回答：
 * “一个 page 被哪些 (vma, vaddr) 映射”，并在 fork/写时复制时维护
 * page 的 refcount 和 mapcount。
 *
 * 当前已完成：数据结构与 API 声明。
 * TODO(M5)：rmap_walk、mm_fork、mm_cow，以及 mm_access 写缺页接入 COW。
 */

/*
 * 简化的 anon_vma：一个匿名页所属的 VMA 集合。
 *
 * Linux 用 anon_vma + anon_vma_chain + 区间树；M5 只做链表。
 */
struct anon_vma {
	unsigned int refcount;
	struct vm_area_struct *vma_list;	/* 通过 vm_anon_next 串起来 */
};

/* rmap_walk 的一个结果：哪个 VMA、哪个 vaddr 映射了这个 page。 */
struct rmap_entry {
	struct vm_area_struct *vma;
	unsigned long vaddr;
};

/*
 * page + vma → vaddr（Linux vma_address 公式）：
 *
 *   vaddr = vm_start + ((page->index - vm_pgoff) << PAGE_SHIFT)
 *
 * page->index < vm_pgoff 时返回 0。
 */
unsigned long vma_address(const struct page *page,
			  const struct vm_area_struct *vma);

/*
 * 反向映射：遍历所有映射了 page 的 (vma, vaddr)。
 *
 * 返回写入 entries 的条数；page 没有 anon_vma 或没有映射时返回 0。
 */
int rmap_walk(struct page *page, struct rmap_entry *entries,
	      unsigned int max_entries);

/*
 * fork：复制 parent 的 VMA/PTE。
 *
 * - 子 mm 的 PTE 指向同一批 page，但全部只读；
 * - 每个共享 page 的 refcount++、mapcount++；
 * - 子 VMA 加入与 parent 相同的 anon_vma。
 *
 * 失败返回 NULL。
 */
struct mm_struct *mm_fork(struct mm_struct *parent);

/*
 * 写时复制：把 vaddr 对应的共享页复制成私有页。
 *
 * 只在 refcount > 1 时需要复制；复制后：
 * - 子/调用方 PTE 指向新页，权限恢复可写；
 * - 旧页 refcount--、mapcount--，最后一个映射消失时归还 pmm。
 */
int mm_cow(struct mm_struct *mm, unsigned long vaddr);

#endif /* TINY_MM_RMAP_H */
