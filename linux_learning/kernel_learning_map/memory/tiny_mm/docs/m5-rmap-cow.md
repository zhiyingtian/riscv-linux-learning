# M5：rmap + COW + fork

> 项目总入口：[../README.md](../README.md)
> 上一阶段：[m4-vma.md](m4-vma.md)
> 状态：**🚧 M5 脚手架已搭好。**
>
> 当前 `make test-m5`：`init`、`page fields`、`vma address` 通过，其余 6 个
> rmap/COW/fork 测试待实现。
>
> 本文档只搭骨架，不直接给完整实现。先把反向映射和 COW 的计数关系想清楚。
>
> 逐函数实现步骤见：[m5-rmap-cow-implementation-guide.md](m5-rmap-cow-implementation-guide.md)。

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

## 理论背景

bin 的技术小屋这几篇正好覆盖 M5 的主线，建议按顺序看：

- [mm2：一步一图带你深入理解 Linux 物理内存管理](<../../articles/bin的技术小屋/mm2_一步一图带你深入理解 Linux 物理内存管理.md>)
  - 重点看 **6.1 匿名页的反向映射**：`page->mapping/index`、`anon_vma`、
    `_refcount` / `_mapcount`、fork 后父子共享页。
- [mm13：一文聊透 Linux 缺页异常的处理 —— 图解 Page Faults](<../../articles/bin的技术小屋/mm13_一文聊透 Linux 缺页异常的处理 —— 图解 Page Faults.md>)
  - 重点看 **9. do_wp_page 进行写时复制**：写保护缺页、`do_wp_page`、
    `wp_page_copy`、新页建立 rmap、旧页 `page_remove_rmap`。
- [mm12：从内核世界透视 mmap 内存映射的本质（源码实现篇）](<../../articles/bin的技术小屋/mm12_从内核世界透视 mmap 内存映射的本质（源码实现篇）.md>)
  - 补充 VMA 建立、`anon_vma` 关联和 mmap 生命周期。

阅读时把文章里的 Linux 结构和 tiny-mm 对照：

| 文章 | tiny-mm |
|---|---|
| `struct anon_vma` / `anon_vma_chain` | `struct anon_vma` / `vm_anon_next` |
| `page->_refcount` / `_mapcount` | `page->refcount` / `mapcount` |
| `page_add_anon_rmap` / `page_remove_rmap` | 同名 API |
| `do_wp_page` / `wp_page_copy` | `do_wp_page`（简化版） |
| `dup_mm` / `copy_page_range` | `dup_mm`（简化版） |

## 与 M4 的关系

M4 的 `mm_access()` 在缺页时分配匿名页并写 PTE；M5 在这之上加：

| 场景 | M4 | M5 |
|---|---|---|
| 缺页 | 分配页、写 PTE | 额外记录 `mapping/index`、`mapcount++` |
| fork | 无 | `dup_mm()` 复制 VMA/PTE，共享页只读 |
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

struct rmap_walk_control {
    void *arg;
    bool (*rmap_one)(struct page *page, struct vm_area_struct *vma,
                     unsigned long addr, void *arg);
    int (*done)(struct page *page);
    struct anon_vma *(*anon_lock)(struct page *page);
    bool (*invalid_vma)(struct vm_area_struct *vma, void *arg);
};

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
```

`rmap_one` 返回 false 表示停止遍历，true 表示继续，和 Linux 5.15 一致。

M5 只做链表，不引入 `anon_vma_chain`、区间树和 `vmacache`。

M5 新增 API 尽量直接使用 Linux 名字（`rmap_walk`、`dup_mm`、`do_wp_page`、
`page_*_rmap`）；M3/M4 的 `mm_*` 是教学封装，阅读 Linux 时的对应关系见文末。

## API

```c
unsigned long vma_address(struct page *page,
                          struct vm_area_struct *vma);

void rmap_walk(struct page *page, struct rmap_walk_control *rwc);

void page_add_anon_rmap(struct page *page, struct vm_area_struct *vma,
                        unsigned long address, bool compound);
void page_add_new_anon_rmap(struct page *page, struct vm_area_struct *vma,
                            unsigned long address, bool compound);
void page_remove_rmap(struct page *page, bool compound);
void page_dup_rmap(struct page *page, bool compound);

/* tmm.h 里的 Linux 风格页辅助函数 */
void get_page(struct page *page);
void put_page(struct page *page);
int page_mapcount(const struct page *page);
bool page_mapped(const struct page *page);
bool PageAnon(const struct page *page);

int anon_vma_fork(struct vm_area_struct *vma, struct vm_area_struct *pvma);

void mmget(struct mm_struct *mm);
void mmput(struct mm_struct *mm);
void mmgrab(struct mm_struct *mm);
void mmdrop(struct mm_struct *mm);

struct mm_struct *dup_mm(struct mm_struct *oldmm);
int do_wp_page(struct vm_fault *vmf);
```

## 反向映射公式

```text
vaddr = vm_start + ((page->index - vm_pgoff) << PAGE_SHIFT)
```

- `page->index` 是页在 anon_vma 内的页偏移；
- `vm_pgoff` 是 VMA 的起始页偏移；
- 越界或 `page->index < vm_pgoff` 时返回 `(unsigned long)-EFAULT`，
  和 Linux 5.15 的 `vma_address` 一致。

## fork 流程

```text
dup_mm(oldmm):
1. mm_create() 建子 mm；
2. 遍历 parent 的 VMA，复制一份挂到 child；
3. 遍历 PTE：子 PTE 指向同一个 page，但清 PTE_WRITE；
4. 共享 page 的 refcount++、mapcount++；
5. 子 VMA 加入 parent 的 anon_vma；
6. 返回 child。
```

## COW 流程

```text
mm_access(child, vaddr, WRITE):  /* 内部触发 do_wp_page() */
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

- `include/rmap.h`：`struct anon_vma`、`struct rmap_walk_control`、Linux 风格 API 声明；
- `struct page` 的 `data/mapcount/mapping/index` 字段；
- `struct vm_area_struct` 的 `anon_vma/vm_anon_next` 字段；
- `struct mm_struct` 的 `mm_users/mm_count` 字段；
- `vma_address()` 公式；
- `mm_create()` 初始化 `mm_users/mm_count`；
- `anon_vma_prepare()` inline 快路径骨架；`__anon_vma_prepare()` / `anon_vma_link()` / `unlink_anon_vmas()` 接口；
- `put_page()` 的 pmm 归还原语；
- 9 个验收测试骨架。

### TODO

- anon_vma 生命周期：`__anon_vma_prepare()`、`anon_vma_link()`、`unlink_anon_vmas()`；
- `mm_mmap()` / `mm_munmap()` / `mm_mprotect()` / `mm_destroy()` 里的 anon_vma 调用点。

1. `rmap_walk(page, rwc)`
   - 遍历 `page->mapping->vma_list`；
   - 用 `vma_address` 过滤出落在 VMA 内的映射；
   - 对每个映射调用 `rwc->rmap_one(...)`，返回 false 时停止。

2. `dup_mm(oldmm)`
   - 用 `anon_vma_fork()` 把子 VMA 挂到父 VMA 的 anon_vma；
   - 复制 VMA/PTE；
   - 共享页 `refcount++`、`mapcount++`；
   - 子 PTE 清 `PTE_WRITE`；
   - 子 VMA 加入 anon_vma。

3. `do_wp_page(struct vm_fault *vmf)`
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

6. `page_add_anon_rmap` / `page_add_new_anon_rmap` / `page_remove_rmap` / `page_dup_rmap`
   - 维护 `mapcount` / `refcount`；
   - `page_add_*` 在建立 PTE 映射时调用；
   - `page_remove_rmap` 在清 PTE 时调用；
   - `page_dup_rmap` 在 fork 复制 PTE 时调用。

7. 匿名页分配时补 4KB 内容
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
| `dup_mm` | `dup_mm` / `dup_mmap` / `copy_page_range` |
| `do_wp_page` | `do_wp_page`（`mm/memory.c`） |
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
- [M5 答疑总结：page、VMA、anon_vma 与 COW](m5-rmap-cow-qa.md)

## 下一步

M5 完成后：

1. 把 `test-m5` 加入 `test-all`；
2. 更新 [../reports/M5.md](../reports/M5.md)；
3. 进入 M6：slab + page 类型。
