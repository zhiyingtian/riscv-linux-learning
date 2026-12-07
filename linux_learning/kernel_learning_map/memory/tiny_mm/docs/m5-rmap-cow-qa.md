# M5 答疑总结：page、VMA、anon_vma 与 COW

> 配套文档：[m5-rmap-cow.md](m5-rmap-cow.md)、
> [m5-rmap-cow-implementation-guide.md](m5-rmap-cow-implementation-guide.md)
>
> 本文只整理概念和常见误区，不包含 M5 核心函数实现。

---

## 0. 一句话理解

```text
VMA      ：进程的一段虚拟地址区间，描述“哪段地址、什么权限”
page     ：一个物理页，描述“物理内存中的一页”
anon_vma ：匿名页反向映射的锚点，描述“哪些 VMA 可能映射这些页”
PTE      ：真正把虚拟地址和物理页连起来的页表项
```

四条关键关系：

```text
VMA      ──anon_vma──► anon_vma
anon_vma ──vma_list──► VMA 集合
page     ──mapping───► anon_vma
PTE      ──pfn───────► page
```

不要把 page 和 VMA 想成直接互指：**PTE 才是映射边，anon_vma 是反向查找的索引。**

---

## 1. 三个对象及其字段归属

### 1.1 字段表

| 对象 | 属于谁 | 关键字段 | 作用 |
|---|---|---|---|
| `struct mm_struct` | 一个进程地址空间 | `pgd/pgd_page`、`vma_list`、`mm_users/mm_count` | 页表根 + VMA 链表 |
| `struct vm_area_struct` | 某个 `mm_struct` | `vm_start/vm_end`、`vm_pgoff`、`vm_flags`、`vm_next`、`anon_vma`、`vm_anon_next` | 描述一段虚拟地址区间 |
| `struct anon_vma` | 独立分配，被 VMA/page 引用 | `refcount`、`vma_list` | 反向映射锚点 |
| `struct page` | pmm 的物理页数组 | `refcount`、`mapcount`、`mapping`、`index`、`data/pgtable` | 描述一个物理页 |
| PTE | 某进程的页表页 | `PFN`、`present/write/user/...` | 把 VA 翻译成物理页 |

### 1.2 结构体与指针关系

```text
【mm_struct】属于一个进程
┌──────────────────────────────────────────────┐
│ mm_users / mm_count                          │
│ vma_list ───────────► VMA1 ──vm_next──► VMA2 │
│ pgd_page ───────────► struct page (PGD 页)   │
│ pgd ────────────────► struct pgd_page        │
└──────────────────────────────────────────────┘

【struct vm_area_struct】属于某个 mm
┌──────────────────────────────────────────────┐
│ vm_mm        ───────► mm_struct              │
│ vm_start / vm_end                            │
│ vm_pgoff                                     │
│ vm_flags                                     │
│ vm_next      ───────► 下一个 VMA（mm 链表）  │
│ anon_vma     ───────► anon_vma A             │
│ vm_anon_next ───────► 下一个 VMA（anon 链表）│
└──────────────────────────────────────────────┘

【struct anon_vma】独立分配
┌──────────────────────────────────────────────┐
│ refcount                                     │
│ vma_list ──► VMA1 ──vm_anon_next──► VMA2     │
└──────────────────────────────────────────────┘

【struct page】属于 pmm 的物理页数组
┌──────────────────────────────────────────────┐
│ refcount / mapcount                          │
│ mapping ───────────► anon_vma A              │
│ index                                        │
│ data（数据页）/ pgtable（页表页）             │
└──────────────────────────────────────────────┘
```

### 1.3 为什么 VMA 同时挂在两个链表上

VMA 里有两个 next 字段，它们不是重复，也不是一个链表：

```c
struct vm_area_struct {
    ...
    struct vm_area_struct *vm_next;        /* mm 的 VMA 链表 */
    struct anon_vma *anon_vma;
    struct vm_area_struct *vm_anon_next;   /* anon_vma 的 VMA 链表 */
};
```

两个链表头分别在两个不同的对象里：

```text
mm_struct->vma_list
    │
    │ 所有 VMA，按 vm_start 排列
    ▼
  VMA1 ──vm_next──► VMA2 ──vm_next──► VMA3

anon_vma->vma_list
    │
    │ 只包含挂到这个 anon_vma 的 VMA
    ▼
  VMA2 ──vm_anon_next──► VMA1
```

为什么要分开：

| 链表 | 链表头 | 节点字段 | 回答的问题 |
|---|---|---|---|
| mm 的 VMA 链表 | `mm->vma_list` | `vm_next` | 这个进程有哪些 VMA？ |
| anon_vma 的 VMA 链表 | `anon_vma->vma_list` | `vm_anon_next` | 哪些 VMA 可能映射这些匿名页？ |

`vm_next` 的链表头在 `mm_struct` 里，所以叫“mm 链表”。字段本身在 VMA 里，VMA 只是链表节点。

例如进程有三个 VMA：

```text
VMA1: 0x400000 - 0x401000  匿名
VMA2: 0x401000 - 0x402000  文件映射
VMA3: 0x500000 - 0x501000  匿名
```

mm 链表包含全部三个：

```text
mm->vma_list: VMA1 → VMA2 → VMA3
```

anon_vma 链表只包含匿名且挂到该 anon_vma 的 VMA：

```text
anon_vma A: VMA1 → VMA3
```

这个例子是为了说明两个链表的区别；Linux 中相邻且兼容的匿名 VMA
通常由更细的 anon_vma 链接关系管理，不应据此认为任意两个匿名 VMA 都会共享 anon_vma。

所以：

- `vm_next` 用于 `mm_mmap()`、`mm_munmap()`、`mm_mprotect()`、`find_vma()`；
- `vm_anon_next` 用于 `rmap_walk()`；
- 同一个 VMA 可以同时出现在两个链表中；
- 文件映射 VMA 可以出现在 mm 链表里，但不出现在 anon_vma 链表里。

---

## 2. `page->index` 和 `vma->vm_pgoff`

### 2.1 先把三种编号分开

理解 `page->index` 和 `vm_pgoff` 之前，先分清三种“编号”：

| 编号 | 例子 | 视角 | 说明 |
|---|---|---|---|
| 虚拟地址 VA | `0x400000` | 进程 | 进程看到的地址 |
| 逻辑页号 | `5` | 底层对象 | 页在对象中的第几页 |
| 物理页帧号 PFN | `100` | 物理内存 | 物理页框编号 |

“底层逻辑页号”中的“底层”，指的是**底层被映射的对象**；“逻辑”指的是**对象内部的页编号**，不是物理地址，也不是进程虚拟地址。

可以把底层对象想成一本书：

```text
底层对象（书）：
                    | <---      VMA       ---> |
  第 0 页   第 1 页   第 2 页   第 3 页   第 4 页   第 5 页
  ┌────────┬────────┬────────┬────────┬────────┬────────┐
  │        │        │        │        │        │        │
  └────────┴────────┴────────┴────────┴────────┴────────┘
                                           ▲
                                    page->index = 4

VMA 从书的第 2 页开始：
  vm_pgoff = 2

VMA 内第 0 页 → 书的第 2 页
VMA 内第 1 页 → 书的第 3 页
VMA 内第 2 页 → 书的第 4 页
```

所以：

```text
page->index  = page 在“书”中的页码
vm_pgoff     = VMA 起始位置在“书”中的页码
index - pgoff = page 在 VMA 中的第几页
```

对匿名页来说，没有真实文件，但内核仍然需要这样一个逻辑对象坐标系，才能从 page 反推出它对应的虚拟地址。

### 2.2 它们分别是什么


`page->index`：

```text
页在底层逻辑对象中的逻辑页号。

不是虚拟地址；
不是 PFN；
不是 struct page * 的地址。
```

`vma->vm_pgoff`：

```text
VMA 起始页在底层逻辑对象中的逻辑页号。

不是虚拟地址；
不是字节偏移；
不是物理页号；
单位是“页”。
```

不同 page 类型下，`index` 的含义不同：

| page 类型 | `page->index` |
|---|---|
| 匿名页 | 匿名对象中的逻辑页偏移 |
| 文件页 | 文件/page cache 中的页偏移 |
| 页表页 | 不能按数据页解释 |

### 2.3 为什么可以相减

因为两者都在同一个“逻辑页号”坐标系里，单位都是页。

```text
VMA 起始地址          = vm_start
VMA 起始逻辑页号      = vm_pgoff
页在 VMA 内的页偏移   = (address - vm_start) / PAGE_SIZE

page->index
    = vm_pgoff + (address - vm_start) / PAGE_SIZE
```

移项：

```text
page->index - vm_pgoff
    = (address - vm_start) / PAGE_SIZE
```

再变回地址：

```text
address = vm_start
        + (page->index - vm_pgoff) * PAGE_SIZE
```

即：

```c
address = vma->vm_start +
          ((page->index - vma->vm_pgoff) << PAGE_SHIFT);
```

所以相减的意义是：

```text
page->index - vm_pgoff
    = 这个页在 VMA 内是第几页
```

### 2.4 例子

```text
VMA:
  vm_start = 0x400000
  vm_end   = 0x403000
  vm_pgoff = 2

page->index = 4
```

计算：

```text
页在 VMA 内的页偏移 = 4 - 2 = 2
虚拟地址 = 0x400000 + 2 * 0x1000
         = 0x402000
```

图示：

```text
逻辑页号：      2         3         4
虚拟地址：   0x400000  0x401000  0x402000
VMA 内第几页：  0         1         2
               ↑
           vm_start / vm_pgoff

page->index = 4
页在 VMA 内第 4 - 2 = 2 页
地址 = 0x400000 + 2 * 0x1000 = 0x402000
```

### 2.5 VMA 拆分时 `vm_pgoff` 要调整

```text
原 VMA:
  [0x400000, 0x403000), vm_pgoff = 2

在 0x401000 拆分：

左 VMA:
  [0x400000, 0x401000), vm_pgoff = 2

右 VMA:
  [0x401000, 0x403000), vm_pgoff = 3   ← 必须调整
```

如果右 VMA 的 `vm_pgoff` 不增加 1，`page->index - vm_pgoff` 就会多算一页。

> tiny-mm M4 为了简化，把 `vm_pgoff` 固定成 0。此时看起来就是
> “页在 VMA 内的偏移”；但 Linux 的 pgoff 可以非 0，不能把这个特例当公式。

---

## 3. 如何通过 `struct page` 找到 PTE

### 3.1 先明确：page 没有直接指向 PTE

一个数据页可能被映射多次：

```text
parent 映射一次
child  映射一次
同一个进程的两个 VMA 各映射一次
...
```

所以没有“一个 page 对应一个固定 PTE”。`struct page` 里也没有 `pte` 字段。

找到 PTE 的路径是：

```text
page
  → page->mapping
  → anon_vma
  → anon_vma->vma_list
  → 候选 VMA
  → page->index + VMA->vm_pgoff → 虚拟地址
  → VMA->vm_mm 的页表
  → PTE
  → 校验 PTE 的 PFN 是否等于 page 的 PFN
```

### 3.2 Linux 5.15 的做法

匿名页：

```text
page->mapping
    │ 带 PAGE_MAPPING_ANON 标志
    ▼
anon_vma
    │ anon_vma_chain / interval tree
    ▼
VMA 集合
```

这里是 Linux 5.15 的真实结构：`anon_vma` 本身不是直接维护一个
`vma_list`，而是通过 `anon_vma_chain` 找到关联的 VMA。
tiny-mm 简化成了直接维护 `anon_vma->vma_list`。

然后对每个 VMA：

1. 用页偏移计算候选虚拟地址；
2. 用 `vma->vm_mm` 找到页表；
3. 走 `pgd → p4d → pud → pmd → pte`；
4. 检查 `pte_present()`；
5. 检查 `pte_pfn(pte) == page_to_pfn(page)`。

Linux 5.15 中常见的封装：

```c
struct page_vma_mapped_walk pvmw = {
    .vma = vma,
    .address = address,
    .page = page,
};

while (page_vma_mapped_walk(&pvmw)) {
    pte_t *pte = pvmw.pte;

    /* 已经确认这个 pte 指向 page */
}
```

`rmap_walk()` 负责遍历 VMA，`page_vma_mapped_walk()` 负责在某个 VMA 内找到真正指向该 page 的 PTE。

### 3.3 tiny-mm 里的对应路径

tiny-mm 是两级页表：

```text
虚拟地址：
  [29:21] PGD index | [20:12] PTE index | [11:0] 页内偏移
```

伪代码：

```c
struct anon_vma *av = page->mapping;
struct vm_area_struct *vma;

for (vma = av->vma_list; vma; vma = vma->vm_anon_next) {
    unsigned long addr;
    pte_t *pte;

    addr = vma_address(page, vma);
    if (addr == (unsigned long)-EFAULT)
        continue;

    /* tiny-mm 目前没有公开 page→PTE 的接口，这里只是示意 */
    pte = pgtable_walk(vma->vm_mm, addr, false);
    if (!pte || !pte_present(*pte))
        continue;

    if (pte_pfn(*pte) != page_to_pfn(page))
        continue;

    /* 找到了一个真实映射 */
}
```

注意：如果 page 被 N 个 VMA/PTE 映射，就要遍历出 N 个结果，不是只找到一个。

### 3.4 从 page 到 PTE 的图

```text
struct page
  mapping ─────────────┐
  index                │
                       ▼
                  struct anon_vma
                    vma_list ──────────┐
                                       ▼
                                  struct VMA
                                    vm_mm ──────────────┐
                                    vm_start           │
                                    vm_pgoff           │
                                                       ▼
                                                  struct mm
                                                    pgd ─────────────┐
                                                                     ▼
                                                          struct pgd_page
                                                            entries[PGD_INDEX(addr)]
                                                                     │ pfn
                                                                     ▼
                                                          struct page (PTE 页)
                                                            pgtable ──────────┐
                                                                             ▼
                                                                  struct pte_page
                                                                    entries[PTE_INDEX(addr)]
                                                                             │
                                                                             ▼
                                                                          PTE
                                                                             │
                                                                             ▼
                                                        pte_pfn(pte) == page_to_pfn(page)
```

其中：

```c
addr = vma_address(page, vma);
```

### 3.5 数据页和页表页不要混淆

`struct page` 既可能描述数据页，也可能描述页表页。

```text
struct page
  ├── data    ──► 4KB 数据内容
  └── pgtable ──► PGD/PTE 页内容
```

- 数据页：要通过 rmap + 页表遍历找到 PTE；
- PTE 页本身：`page->pgtable` 指向 `struct pte_page`，但这不是“数据页的 PTE”。

---

## 4. fork 和 COW 时到底发生了什么

### 4.1 fork 后、COW 前

```text
parent mm P                          child mm C
┌──────────────┐                    ┌──────────────┐
│ VMA P        │                    │ VMA C        │
│ vm_start ... │                    │ vm_start ... │
│ anon_vma ────┼────────┐   ┌───────┼─ anon_vma    │
└──────────────┘        ▼   ▼       └──────────────┘
                    ┌─────────────┐
                    │ anon_vma A  │
                    │ refcount=2  │
                    │ vma_list:   │
                    │   C → P     │
                    └──────▲──────┘
                           │ page->mapping
                    ┌──────┴──────┐
                    │ page        │
                    │ refcount=2  │
                    │ mapcount=2  │
                    │ index=5     │
                    └──────▲──────┘
                           │ pfn
              ┌────────────┴────────────┐
              │                         │
        PTE_P[0x400000]           PTE_C[0x400000]
        writable=1                writable=0
```

要点：

- **复制的是 VMA 和 PTE**；
- **page 是共享的，不是复制**；
- tiny-mm 的简化实现只把子 PTE 清成只读，父 PTE 暂时保留可写。
  真实 Linux fork 会把父、子私有可写 PTE 都设成只读，后续任一进程写都会触发 COW；
- 当任一进程写共享页时，再触发 COW；
- 父子 VMA 的 `vm_flags` 通常相同，变化的是 PTE 的写权限位；
- `anon_vma->refcount`、`page->refcount`、`page->mapcount` 都增加。

### 4.2 COW 后

```text
parent PTE_P ──► page old   ref=1, map=1, mapping=A, index=5
child  PTE_C ──► page new   ref=1, map=1, mapping=A, index=5
```

变化：

```text
PFN             old → new
page->data      复制到新页
refcount/mapcount 重新分配
PTE_C           指向新页，并恢复写权限
```

不变：

```text
虚拟地址
VMA
vm_start
vm_pgoff
page->index
```

`page->mapping` 不一定不变：tiny-mm 中父子 VMA 简化为共享同一个 anon_vma，
所以旧页和新页都可以继续指向同一个 anon_vma；Linux 中子进程通常有自己的
anon_vma，新页通常会映射到子进程一侧的匿名映射关系。

### 4.3 不是所有写都会分配新页

COW 的前提是 page 还被共享：

```text
refcount > 1  → 分配新页，复制内容
refcount == 1 → 不需要复制，直接把 PTE 改成可写
```

例如 fork 后父进程先退出，page 只剩子进程一个引用，子进程再写就不需要复制。

---

## 5. `mm_struct`、VMA 和页表是独立的吗

前面已经知道 fork 会复制 VMA/PTE、共享 page。这里进一步回答：

> 父子进程的地址空间和页表，到底独立到什么程度？

### 5.1 普通 fork：地址空间元数据独立

普通 `fork()` 后：

```text
父进程 mm_struct P              子进程 mm_struct C
      │                               │
      ├── VMA 链表                    ├── VMA 链表（拷贝）
      ├── PGD 页                      ├── PGD 页（新分配）
      └── PTE 页                      └── PTE 页（新分配）
```

所以：

```text
mm_struct P  != mm_struct C
VMA P        != VMA C
PGD_P        != PGD_C
PTE_P        != PTE_C
```

VMA 是独立拷贝，页表页也是独立分配的。

但是页表项里指向的数据页，初始是共享的：

```text
parent PTE_P ──pfn 100──┐
                        ├──► 同一个物理页 100
child  PTE_C ──pfn 100──┘
```

图示：

```text
parent mm P                    child mm C
┌──────────────┐              ┌──────────────┐
│ PGD_P        │              │ PGD_C        │
└──────┬───────┘              └──────┬───────┘
       ▼                             ▼
┌──────────────┐              ┌──────────────┐
│ PTE_P        │              │ PTE_C        │
│ pfn = 100    │              │ pfn = 100    │
└──────┬───────┘              └──────┬───────┘
       │                             │
       └──────────┬──────────────────┘
                  ▼
          ┌──────────────┐
          │ 物理页 100   │
          │ refcount=2   │
          │ mapcount=2   │
          └──────────────┘
```

一句话：

> **页表页独立，页表项初始相同，数据页共享。**

### 5.2 COW 后：页表仍然独立，数据页分叉

子进程写之后：

```text
parent PTE_P → 物理页 100
child  PTE_C → 物理页 200
```

图示：

```text
parent mm P                    child mm C
  PTE_P → pfn 100                PTE_C → pfn 200
              │                              │
              ▼                              ▼
        物理页 100                      物理页 200
        ref=1,map=1                     ref=1,map=1
```

变化的是：

- 子进程 PTE 指向的 PFN；
- 子进程 PTE 的写权限；
- 新旧页的 `refcount/mapcount`。

没有变的是：

- 父子各自的 `mm_struct`；
- 父子各自的 VMA；
- 父子各自的 PGD/PTE 页表页。

### 5.3 线程和 vfork 为什么不同

线程通过 `CLONE_VM` 创建，共享同一个 `mm_struct`：

```text
线程 1 ──┐
线程 2 ──┼──► 同一个 mm_struct
线程 3 ──┘
```

因此线程之间：

- 共享 VMA 链表；
- 共享同一套 PGD/PTE；
- 一个线程 `mmap`，其他线程立刻可见；
- 不需要为每个线程复制页表。

`vfork()` 也类似：子进程先共享父进程的 mm，直到 `exec()` 或 `exit()`。

用一张表对比：

| 场景 | `mm_struct` | VMA | PGD/PTE | 数据页 |
|---|---|---|---|---|
| `fork()` | 独立 | 独立拷贝 | 独立拷贝 | 初始共享，写时 COW |
| 线程 / `CLONE_VM` | 共享 | 共享 | 共享 | 共享 |
| `vfork()` | 先共享，exec/exit 后分开 | 先共享 | 先共享 | 共享 |

### 5.4 `mm_users` 和 `mm_count`

`mm_struct` 里有两个计数：

```text
mm_users：有多少个“用户”在使用这个地址空间
mm_count：mm_struct 本身有多少个引用
```

普通 fork 后：

```text
parent mm_users = 1
child  mm_users = 1
```

线程共享同一个 mm：

```text
mm_users = 线程数
```

`mm_struct` 不会因为 fork 就复制物理数据页；它复制的是地址空间元数据和页表结构。

### 5.5 tiny-mm 里的对应关系

`dup_mm()` 做的是：

```text
1. mm_create()        → 子进程新的 mm_struct、新的 PGD 页
2. 复制 VMA 链表      → 子进程自己的 VMA
3. anon_vma_fork()    → 建立匿名反向映射关系
4. 复制已有 PTE       → 子进程自己的 PTE 页
5. 子 PTE 清 PTE_WRITE → 写时触发 COW
6. page_dup_rmap()    → 共享页 refcount++、mapcount++
```

`page_dup_rmap()` 同时增加两个计数是 tiny-mm 的简化。Linux 5.15 中
`page_dup_rmap()`主要增加映射计数，引用计数通常由复制 PTE 的调用点通过
`get_page()`增加。

因此：

```text
子 mm_struct     独立
子 VMA           独立
子 PGD/PTE 页    独立
数据 page        共享
```

注意：`anon_vma` 不属于页表。tiny-mm 里父子 VMA 可以共享同一个 anon_vma；Linux 里子进程通常有自己的 anon_vma，并通过 parent 指针建立关系。

---

## 6. 虚拟地址、PFN、`struct page *` 的区别

这是最容易混淆的一组概念：

| 名称 | 例子 | 存在哪里 | COW 后 |
|---|---|---|---|
| 用户虚拟地址 VA | `0x400000` | 进程地址空间/页表索引 | 不变 |
| 物理页帧号 PFN | `100`、`200` | PTE 的值里 | 改变 |
| `struct page *` | `0xffffea...` | 内核页描述符数组 | 新页对应新指针 |
| `page->index` | `5` | `struct page` | 不变 |

`struct page *` 不是用户虚拟地址；PTE 里存的也不是 `struct page *`，而是 PFN。

COW 的页表变化：

```text
COW 前：
  用户 VA 0x400000
        │
        ▼
  PTE[0x400000]
     PFN = 100
     writable = 0
        │
        ▼
  物理页 100

COW 后：
  用户 VA 0x400000          ← 不变
        │
        ▼
  PTE[0x400000]             ← 同一个 PTE 槽位
     PFN = 200              ← 变了
     writable = 1
        │
        ▼
  物理页 200
```

所以“虚拟地址没变，但 PFN 变了”并不矛盾：

> **虚拟地址是页表查找的 key；PFN 是页表项里的 value。COW 换的是 value。**

---

## 7. `anon_vma->vma_list` 和 `page->mapcount` 不是一回事

`vma_list` 是候选集合：

```text
哪些 VMA 可能映射这个 anon_vma 的页
```

`mapcount` 是真实计数：

```text
当前有多少个 PTE 真正映射这个 page
```

COW 后：

```text
anon_vma A
  vma_list: C → P

page old
  mapcount = 1   （只剩父进程 PTE）

page new
  mapcount = 1   （子进程 PTE）
```

子 VMA C 仍然在 `A->vma_list` 里，因为 `vma_list` 不跟踪“具体某个 page 的实时 PTE”。所以对旧页做 rmap 时，可能算出子 VMA 的地址，但最终必须检查 PTE：

```text
pte_present(pte)
pte_pfn(pte) == page_to_pfn(old_page)
```

否则会把“候选 VMA”误认为“真实映射”。

---

## 8. 常见误区

1. **`page->index` 是虚拟地址**
   - 错。它是逻辑页号，要配合 `vm_pgoff` 才能算出虚拟地址。

2. **`vm_pgoff` 是字节偏移**
   - 错。单位是页。

3. **`page->mapping` 指向 VMA**
   - 错。匿名页指向 `anon_vma`；文件页指向 `address_space`。

4. **fork 会复制 page**
   - 错。fork 复制 VMA/PTE，page 是共享的。

5. **COW 一定分配新页**
   - 错。`refcount == 1` 时可以直接复用。

6. **一个 page 对应一个 PTE**
   - 错。一个 page 可以被多个 VMA/PTE 映射。

7. **PTE 里存 `struct page *`**
   - 错。PTE 存 PFN + 权限位。

8. **`anon_vma->vma_list` 就是真实映射列表**
   - 错。它是候选 VMA 集合，最终要通过地址和 PTE 校验。

9. **`vm_next` 是 anon_vma 链表**
   - 错。`vm_next` 的链表头是 `mm->vma_list`；`vm_anon_next` 才是 anon_vma 链表。

10. **fork 后父子页表是共享的**
    - 错。普通 fork 后父子 PGD/PTE 页表页是独立的；共享的是页表项初始指向的数据页。

---

## 9. 自测问题

1. `page->index - vm_pgoff` 的物理意义是什么？
2. 为什么 VMA 拆分成左右两段时，右边 VMA 的 `vm_pgoff` 要调整？
3. fork 后、COW 前，哪些对象被复制，哪些被共享？
4. COW 后新页的 `index`、`mapping`、PFN 分别变不变？
5. 为什么 `struct page` 不能直接找到 PTE？
6. `anon_vma->vma_list` 和 `page->mapcount` 有什么区别？
7. 为什么虚拟地址不变，PFN 却可以变？
8. `vm_next` 和 `vm_anon_next` 分别属于哪个链表？
9. 普通 fork 后，父子进程哪些结构独立，哪些共享？
10. 为什么说“页表独立，但数据页可以共享”？

参考答案都在本文对应章节。

---

## 10. 相关代码和文档

- [`include/vma.h`](../include/vma.h)：VMA 字段
- [`include/rmap.h`](../include/rmap.h)：anon_vma 与 rmap API
- [`include/pgtable.h`](../include/pgtable.h)：页表类型和 mm
- [`src/rmap.c`](../src/rmap.c)：`vma_address()` 和 M5 TODO
- [m5-rmap-cow.md](m5-rmap-cow.md)：M5 设计说明
- [m5-rmap-cow-implementation-guide.md](m5-rmap-cow-implementation-guide.md)：逐函数实现指南
