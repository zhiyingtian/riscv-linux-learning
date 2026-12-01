# M5：rmap + COW + fork

> 项目总入口：[../README.md](../README.md)
> 上一阶段：[m4-vma.md](m4-vma.md)
> 状态：**🚧 M5 脚手架已搭好。**
>
> 当前 `make test-m5`：`init`、`page fields`、`vma address` 通过，其余 6 个
> rmap/COW/fork 测试待实现。
>
> 本文档只搭骨架，不直接给完整实现。先把反向映射和 COW 的计数关系想清楚。

## 目标

M4 已经有正向映射：

```text
VMA → PTE → page
```

M5 反过来回答：

```text
page → 哪些 (vma, vaddr) 映射了它？
```

并在 fork 和写时复制时维护：

- `page->refcount`：总引用数；
- `page->mapcount`：被多少个用户 PTE 映射；
- `page->mapping` / `page->index`：匿名页所属的 anon_vma 和页偏移；
- `mm->mm_users` / `mm->mm_count`：mm 生命周期。

要掌握：

- `_refcount` 和 `_mapcount` 的区别；
- 匿名页 rmap：`anon_vma` / `anon_vma_chain` 的简化模型；
- `vma_address(page, vma)` 的公式；
- `fork` 时复制 VMA/PTE、共享页只读；
- 写缺页触发 COW，复制内容并更新计数；
- 最后一个映射消失时页才回 pmm。

## 与 M4 的关系

M4 的 `mm_access()` 在缺页时分配匿名页并写 PTE；M5 在这之上加：

| 场景 | M4 | M5 |
|---|---|---|
| 缺页 | 分配页、写 PTE | 额外记录 `mapping/index`、`mapcount++` |
| fork | 无 | `mm_fork()` 复制 VMA/PTE，共享页只读 |
| 写缺页 | 直接写 | 共享页触发 COW，复制后写 |
| munmap | 清 PTE、还页 | 按 `mapcount` 判断是否最后一个映射 |
| 销毁 | 回收匿名页 | 按 refcount/mapcount 归还共享页 |

## 数据结构

### `struct page` 新增（[tmm.h](../include/tmm.h)）

```c
void *data;                  /* 数据页的 4KB 内容 */
int mapcount;                /* 被多少个 PTE 映射 */
struct anon_vma *mapping;    /* 匿名页所属的 anon_vma */
unsigned long index;         /* 页在 anon_vma 中的索引 */
```

`page_address(page)` 返回 `page->data`，M4 的页表页继续用 `page->pgtable`。

### `struct vm_area_struct` 新增（[vma.h](../include/vma.h)）

```c
struct anon_vma *anon_vma;        /* 所属 anon_vma */
struct vm_area_struct *vm_anon_next; /* anon_vma 的 VMA 链表 */
```

### `struct mm_struct` 新增（[pgtable.h](../include/pgtable.h)）

```c
unsigned int mm_users;  /* 共享同一 mm 的用户数 */
unsigned int mm_count;  /* mm 结构本身引用计数 */
```

### rmap 结构（[rmap.h](../include/rmap.h)）

```c
struct anon_vma {
    unsigned int refcount;
    struct vm_area_struct *vma_list;  /* 通过 vm_anon_next 串起来 */
};

struct rmap_entry {
    struct vm_area_struct *vma;
    unsigned long vaddr;
};
```

M5 只做链表，不引入 `anon_vma_chain`、区间树和 `vmacache`。

## API

```c
unsigned long vma_address(const struct page *page,
                          const struct vm_area_struct *vma);

int rmap_walk(struct page *page, struct rmap_entry *entries,
              unsigned int max_entries);

struct mm_struct *mm_fork(struct mm_struct *parent);
int mm_cow(struct mm_struct *mm, unsigned long vaddr);
```

## 反向映射公式

```text
vaddr = vm_start + ((page->index - vm_pgoff) << PAGE_SHIFT)
```

- `page->index` 是页在 anon_vma 内的页偏移；
- `vm_pgoff` 是 VMA 的起始页偏移；
- `page->index < vm_pgoff` 时返回 0。

## fork 流程

```text
mm_fork(parent):
1. mm_create() 建子 mm；
2. 遍历 parent 的 VMA，复制一份挂到 child；
3. 遍历 PTE：子 PTE 指向同一个 page，但清 PTE_WRITE；
4. 共享 page 的 refcount++、mapcount++；
5. 子 VMA 加入 parent 的 anon_vma；
6. 返回 child。
```

## COW 流程

```text
mm_access(child, vaddr, WRITE):
1. find_vma / 权限检查；
2. 若 PTE 不可写且 page->refcount > 1：
   - pmm_alloc_pages(0) 分配新页；
   - 复制 page_address(old) 的 4KB 内容；
   - 新页 refcount=1、mapcount=1；
   - 旧页 refcount--、mapcount--；
   - 子 PTE 指向新页，恢复 PTE_WRITE；
3. 返回新页。
```

## 已完成 / TODO

### 已完成

- `include/rmap.h`：`struct anon_vma`、`struct rmap_entry`、API 声明；
- `struct page` 的 `data/mapcount/mapping/index` 字段；
- `struct vm_area_struct` 的 `anon_vma/vm_anon_next` 字段；
- `struct mm_struct` 的 `mm_users/mm_count` 字段；
- `vma_address()` 公式；
- `mm_create()` 初始化 `mm_users/mm_count`；
- 9 个验收测试骨架。

### TODO

1. `rmap_walk(page, entries, max)`
   - 遍历 `page->mapping->vma_list`；
   - 用 `vma_address` 过滤出落在 VMA 内的映射；
   - 返回条数。

2. `mm_fork(parent)`
   - 复制 VMA/PTE；
   - 共享页 `refcount++`、`mapcount++`；
   - 子 PTE 清 `PTE_WRITE`；
   - 子 VMA 加入 anon_vma。

3. `mm_cow(mm, vaddr)`
   - `refcount > 1` 时复制数据页；
   - 更新新旧页的 refcount/mapcount；
   - 更新 PTE 指向新页并恢复写权限。

4. `mm_access()` 接入 COW
   - 写缺页时先尝试 COW；
   - 不再直接覆盖共享页。

5. `mm_munmap()` / `mm_destroy()` 的共享页回收
   - 清 PTE 后 `mapcount--`；
   - `mapcount == 0` 时 `refcount--`，最后一个引用归还 pmm；
   - 释放 `page->data`。

6. 匿名页分配时补 4KB 内容
   - `mm_access()` 硬缺页分配页后 `page->data = calloc(1, PAGE_SIZE)`；
   - 记录 `page->mapping = vma->anon_vma`、`page->index`。

## 9 个脚手架测试

| 测试 | 目标 | 当前 |
|---|---|---|
| `init` | `mm_users/mm_count` 初始为 1 | ✅ PASS |
| `page fields` | 新页的 data/mapcount/mapping/index 为初值 | ✅ PASS |
| `vma address` | `vma_address` 公式正确 | ✅ PASS |
| `fork shared` | fork 后共享页 refcount/mapcount=2，子 PTE 指向同一页 | ❌ TODO |
| `rmap walk` | 一个页被两个 VMA 映射，rmap_walk 找到两条 | ❌ TODO |
| `cow` | 子写触发 COW，新旧页内容独立 | ❌ TODO |
| `shared munmap` | 子 unmap 后父仍映射，最后一个 unmap 才还页 | ❌ TODO |
| `mapcount` | refcount/mapcount 随 fork/COW 正确变化 | ❌ TODO |
| `mm users` | fork/destroy 后 mm_users/mm_count 正确 | ❌ TODO |

当前预期：

```text
[PASS] init
[PASS] page fields
[PASS] vma address
[FAIL] fork shared
[FAIL] rmap walk
[FAIL] cow
[FAIL] shared munmap
[FAIL] mapcount
[FAIL] mm users
---------------------------------
6 test(s) failed
```

实现 TODO 后应变成 9/9。

## 运行

```bash
make test-m5
```

M5 脚手架暂不加入 `test-all`，避免打断 M2–M4 回归：

```bash
make test-all   # M2c + M2d + M3 + M4 + M2a + M2b
```

debug：

```bash
make debug-m5
```

## 和 Linux 5.15 对照

| tiny-mm | Linux 5.15 |
|---|---|
| `struct anon_vma` | `struct anon_vma`（`include/linux/rmap.h:29`） |
| `page->mapping` | `page->mapping`（匿名页指向 anon_vma） |
| `page->index` | `page->index` |
| `page->mapcount` | `_mapcount` |
| `vma_address` | `vma_address`（`mm/internal.h:389`） |
| `rmap_walk` | `rmap_walk`（`mm/rmap.c:2363`） |
| `mm_fork` | `dup_mmap` / `copy_page_range` |
| `mm_cow` | `do_wp_page`（`mm/memory.c`） |
| `mapcount++` | `page_add_anon_rmap`（`mm/rmap.c`） |

Linux 还有：

- `anon_vma_chain`、区间树、`vmacache`；
- 文件页 rmap（`address_space->i_mmap`）；
- `mm_users/mm_count` 的完整生命周期和 `mmput/mmdrop`；
- TLB shootdown、`page_vma_mapped_walk`。

## 主动注入 bug

实现后逐个验证：

1. **fork 忘记 `refcount++`** → 共享页被提前释放；
2. **COW 忘记复制内容** → 父子页内容互相影响；
3. **`mapcount` 与 PTE 数不一致** → rmap 找错映射数；
4. **`vma_address` 用 vaddr 代替 `page->index`** → 反算地址错；
5. **最后一个 unmap 忘记还页** → 页泄漏；
6. **`mm_destroy` 多减 `mm_users`** → mm 提前释放。

## 延伸阅读

- [M4：VMA + 缺页](m4-vma.md)
- [M3 页表与 PFN 问答](m3-pgtable-qa.md)

## 下一步

M5 完成后：

1. 把 `test-m5` 加入 `test-all`；
2. 更新 [../reports/M5.md](../reports/M5.md)；
3. 进入 M6：slab + page 类型。
