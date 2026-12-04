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
 * API 命名尽量对齐 Linux 5.15：
 *   - rmap_walk + struct rmap_walk_control；
 *   - dup_mm / do_wp_page；
 *   - page_add_anon_rmap / page_remove_rmap / page_dup_rmap；
 *   - page_mapcount / page_mapped / PageAnon（见 tmm.h）。
 *
 * 当前已完成：
 *   - 数据结构与 API 声明；
 *   - anon_vma_prepare() 的 inline 快路径骨架。
 *
 * TODO(M5)：__anon_vma_prepare、anon_vma_link、unlink_anon_vmas、
 * rmap_walk、page_*_rmap、anon_vma_fork、dup_mm、do_wp_page，
 * 以及 mm_access 写缺页接入 COW。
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

/*
 * anon_vma 生命周期，命名对齐 Linux 5.15：
 *   anon_vma_prepare() / __anon_vma_prepare() / unlink_anon_vmas()
 *
 * Linux 里 anon_vma_prepare() 是头文件里的 inline 快路径，
 * 真正分配 anon_vma 的逻辑放在 __anon_vma_prepare()。
 *
 * 这里保留 inline 快路径作为脚手架；__anon_vma_prepare() 等函数体
 * 在 src/rmap.c 中留空，由你实现。
 */
int __anon_vma_prepare(struct vm_area_struct *vma);

static inline int anon_vma_prepare(struct vm_area_struct *vma)
{
	if (vma->anon_vma)
		return 0;

	return __anon_vma_prepare(vma);
}

/*
 * 把 VMA 挂到已有的 anon_vma 上（VMA split 等场景使用），并增加引用。
 * Linux 对应 anon_vma_chain_link() 的简化版。
 */
void anon_vma_link(struct vm_area_struct *vma, struct anon_vma *anon_vma);

/*
 * 从 anon_vma->vma_list 摘掉 VMA，并减少 anon_vma 引用。
 * 最后一个引用消失时释放 anon_vma。
 *
 * Linux 对应 unlink_anon_vmas()。
 */
void unlink_anon_vmas(struct vm_area_struct *vma);

/*
 * 简化的 vm_fault，对应 Linux 5.15 的 struct vm_fault。
 * M5 只保留 vma/address/pgoff/flags；mm 从 vmf->vma->vm_mm 取。
 */
enum fault_flag {
	FAULT_FLAG_WRITE = 1 << 0,
};

struct vm_fault {
	struct vm_area_struct *vma;
	unsigned int gfp_mask;
	unsigned long pgoff;
	unsigned long address;
	enum fault_flag flags;
};

/*
 * rmap 遍历控制块，对应 Linux 的 struct rmap_walk_control。
 *
 * rmap_one 返回 false 表示停止遍历，true 表示继续（和 Linux 5.15 一致）。
 * done / anon_lock / invalid_vma 在 M5 可以先留 NULL。
 */
struct rmap_walk_control {
	void *arg;
	bool (*rmap_one)(struct page *page, struct vm_area_struct *vma,
			 unsigned long addr, void *arg);
	int (*done)(struct page *page);
	struct anon_vma *(*anon_lock)(struct page *page);
	bool (*invalid_vma)(struct vm_area_struct *vma, void *arg);
};

/*
 * page + vma → vaddr（Linux vma_address 公式）：
 *
 *   vaddr = vm_start + ((page->index - vm_pgoff) << PAGE_SHIFT)
 *
 * 越界或 page->index < vm_pgoff 时返回 (unsigned long)-EFAULT，
 * 和 Linux 5.15 的 vma_address 一致。
 */
unsigned long vma_address(struct page *page,
			  struct vm_area_struct *vma);

/*
 * 反向映射：遍历所有映射了 page 的 (vma, vaddr)，对每个映射调用
 * rwc->rmap_one(page, vma, vaddr, rwc->arg)。
 *
 * 对应 Linux：
 *   void rmap_walk(struct page *page, struct rmap_walk_control *rwc);
 */
void rmap_walk(struct page *page, struct rmap_walk_control *rwc);

/*
 * 对应 Linux 的 page_add_anon_rmap / page_add_new_anon_rmap /
 * page_remove_rmap / page_dup_rmap。
 *
 * compound 参数在 M5 不用，保留是为了和 Linux 签名一致。
 */
void page_add_anon_rmap(struct page *page, struct vm_area_struct *vma,
			unsigned long address, bool compound);
void page_add_new_anon_rmap(struct page *page, struct vm_area_struct *vma,
			    unsigned long address, bool compound);
void page_remove_rmap(struct page *page, bool compound);
void page_dup_rmap(struct page *page, bool compound);

/*
 * 对应 Linux anon_vma_fork：把子 VMA 挂到父 VMA 的 anon_vma。
 */
int anon_vma_fork(struct vm_area_struct *vma, struct vm_area_struct *pvma);

/*
 * fork：复制 oldmm 的 VMA/PTE。
 *
 * 对应 Linux dup_mm（简化掉 task_struct 参数）：
 * - 子 mm 的 PTE 指向同一批 page，但全部只读；
 * - 每个共享 page 的 refcount++、mapcount++；
 * - 子 VMA 加入与 parent 相同的 anon_vma。
 *
 * 失败返回 NULL。
 */
struct mm_struct *dup_mm(struct mm_struct *oldmm);

/*
 * 写时复制：把 vaddr 对应的共享页复制成私有页。
 *
 * 对应 Linux do_wp_page(struct vm_fault *vmf)：
 * - 只在 refcount > 1 时需要复制；
 * - 复制后调用方 PTE 指向新页，权限恢复可写；
 * - 旧页 refcount--、mapcount--，最后一个映射消失时归还 pmm。
 */
int do_wp_page(struct vm_fault *vmf);

#endif /* TINY_MM_RMAP_H */
