# M5 逐函数实现指南：rmap + COW + fork

> 配套文档：[m5-rmap-cow.md](m5-rmap-cow.md)
>
> 目标：把 M5 的每个 TODO 函数拆成“先做什么、再做什么、为什么、怎么验证”。
> 下面的代码是**步骤示意**，不是完整答案；建议先按步骤自己写，再对照测试。
>
> 当前脚手架状态：`vma_address()` 和 `put_page()` 已提供；`anon_vma_prepare()`
> 只有头文件里的 inline 快路径骨架，`__anon_vma_prepare()` / `anon_vma_link()` /
> `unlink_anon_vmas()` 函数体是 TODO；`src/vma.c` / `src/pgtable.c` / `Makefile`
> 保持 M4 状态，**anon_vma 的调用点也留给你自己接**。

---

## 0. 先建立 6 个不变量

M5 最容易错的地方不是函数写不出来，而是**计数和生命周期**对不上。先记住：

```text
1. 新分配的匿名数据页：
   refcount = 1    （pmm 分配时给的）
   mapcount = 0
   data     = NULL
   mapping  = NULL
   index    = 0

2. 第一次建立用户 PTE 后：
   refcount = 1
   mapcount = 1
   mapping  = vma->anon_vma
   index    = vma->vm_pgoff + ((address - vm_start) >> PAGE_SHIFT)

3. fork 共享同一个数据页：
   每个子 PTE 让 refcount++、mapcount++
   child PTE 必须是只读的

4. COW 复制：
   新页 refcount = 1、mapcount = 1
   旧页 refcount--、mapcount--

5. 清除一个 PTE：
   mapcount--
   refcount--（通过 put_page）
   最后一个引用才真正 free(data) + pmm_free_pages()

6. 页表页（PGD/PTE）不能用 put_page()：
   它们由 pgtable_free_page() 释放。
```

M5 的简化模型近似于“每个 PTE 对应一个 refcount”；Linux 真正实现里
`_refcount` 和 `_mapcount` 可以分离，但 M5 先按这个模型把测试跑通。

---

## 1. 推荐实现顺序

不要一上来写 `do_wp_page()`。按下面顺序，每一步都能用测试验证：

```text
1. anon_vma 生命周期：__anon_vma_prepare() / anon_vma_link() / unlink_anon_vmas()
2. mm_mmap() 调用 anon_vma_prepare()，并处理 VMA 合并/拆分时的 link/unlink
3. mm_access() 首次缺页：data + mapping/index + page_add_new_anon_rmap
4. rmap_walk() + page_add/remove/dup
5. anon_vma_fork() + dup_mm()
6. do_wp_page() + mm_access() 写缺页接入 COW
7. mm_munmap() / mm_destroy() 改成 page_remove_rmap()
```

对应的测试：

| 步骤 | 测试 |
|---|---|
| 1–2 | 先保持 `make test-m4` 通过；为 `fork shared` / `rmap walk` 做准备 |
| 3 | `page fields`、`mapcount` 的前半段 |
| 4–5 | `fork shared`、`rmap walk`、`mm users` |
| 6 | `cow`、`mapcount` |
| 7 | `shared munmap` |

---

## 2. `vma_address(page, vma)`

这个函数已经实现，但必须理解，因为 `rmap_walk()` 靠它把“页”换算成“虚拟地址”。

### 作用

已知：

```text
page->index   ：页在 anon_vma 内的页偏移
vma->vm_start ：VMA 起始虚拟地址
vma->vm_pgoff ：VMA 起始页偏移
```

求：

```text
这个 page 在 vma 中对应的 vaddr
```

### 公式

```c
vaddr = vma->vm_start +
        ((page->index - vma->vm_pgoff) << PAGE_SHIFT);
```

### 步骤

1. `page` 或 `vma` 为空，返回 `(unsigned long)-EFAULT`。
2. `page->index < vma->vm_pgoff`，说明页在 VMA 起点之前，返回 `-EFAULT`。
3. 计算 `address`。
4. `address < vm_start` 或 `address >= vm_end`，返回 `-EFAULT`。
5. 返回 `address`。

### 测试对应

`test_vma_address()`：

```c
page.index = 5;
vma.vm_start = 0x400000;
vma.vm_end = 0x404000;
vma.vm_pgoff = 2;

vma_address(&page, &vma) == 0x403000;
```

---

## 3. anon_vma 生命周期与 `mm_mmap()` 调用点

当前脚手架在 `include/rmap.h` 里提供了 Linux 风格的接口骨架：

```c
int __anon_vma_prepare(struct vm_area_struct *vma);

static inline int anon_vma_prepare(struct vm_area_struct *vma)
{
    if (vma->anon_vma)
        return 0;

    return __anon_vma_prepare(vma);
}

void anon_vma_link(struct vm_area_struct *vma, struct anon_vma *anon_vma);
void unlink_anon_vmas(struct vm_area_struct *vma);
```

`src/rmap.c` 里这三个函数体是 TODO。Linux 5.15 的对应关系：

```text
anon_vma_prepare()      inline 快路径：已有 anon_vma 就直接返回
__anon_vma_prepare()    慢路径：分配 anon_vma 并建立关系
anon_vma_link()         anon_vma_chain_link() 的简化版
unlink_anon_vmas()      从 anon_vma 的 VMA 集合中摘除
```

### 3.1 `__anon_vma_prepare(vma)`

目标：让 `vma->anon_vma` 指向一个可用的 anon_vma，并且 VMA 在 `vma_list` 里。

步骤：

1. `vma == NULL`，返回 `-EINVAL`。
2. `vma->anon_vma != NULL`，说明已经准备好，返回 0。
3. `calloc(1, sizeof(*anon_vma))`；失败返回 `-ENOMEM`。
4. 初始化：
   ```c
   anon_vma->refcount = 1;
   anon_vma->vma_list = NULL;
   ```
5. 把 VMA 头插到 `anon_vma->vma_list`，并设置 `vma->anon_vma` / `vma->vm_anon_next`。
6. 返回 0。

关键点：

- 第 5 步只是“建立链表”，**不要在这里再调用会 `refcount++` 的 `anon_vma_link()`**；
  否则初始引用会变成 2。
- 如果先设 `refcount = 0`，再调用 `anon_vma_link()`，也可以得到 1；
  两种写法选一种，但不要重复加引用。
- 失败路径只释放已经分配的东西。

### 3.2 `anon_vma_link(vma, anon_vma)`

用于把“新拆出来的 VMA”挂到已有的 anon_vma 上：

1. 空指针直接返回。
2. `anon_vma->refcount++`。
3. `vma->anon_vma = anon_vma`。
4. 头插到 `anon_vma->vma_list`，更新 `vma->vm_anon_next`。

它不负责分配 anon_vma。调用后，这个 VMA 就持有 anon_vma 的一个引用。

### 3.3 `unlink_anon_vmas(vma)`

用于 VMA 合并、删除、`mm_munmap()`、`mm_destroy()`：

1. `vma->anon_vma == NULL`：清空 `vm_anon_next` 后返回。
2. 在 `anon_vma->vma_list` 中找到并摘掉 `vma`。
3. 清空 `vma->anon_vma` 和 `vma->vm_anon_next`。
4. `anon_vma->refcount--`。
5. refcount 变成 0 时 `free(anon_vma)`。

常见错误：

- 找不到 VMA 时还继续减 refcount；
- 摘链后忘记清空 `vma->anon_vma`；
- anon_vma 还有引用就提前 `free()`；
- VMA 已经 `free()` 后还去访问 `vma->vm_anon_next`。

### 3.4 在 `mm_mmap()` 接上调用点

当前 `src/vma.c` 保持 M4 状态，没有调用 anon_vma。你需要在实现时补：

1. 新 VMA 字段填好后、插入/合并前，调用：
   ```c
   if (anon_vma_prepare(vma) != 0) {
       free(vma);
       return -ENOMEM;
   }
   ```
2. 如果新 VMA 被合并、最终 `free(vma)`，先 `unlink_anon_vmas(vma)`，
   再释放新 VMA；不要留下一个只被临时 VMA 引用的 anon_vma。
3. VMA 拆分（`mm_munmap()` 中间挖洞、`mm_mprotect()` 左右拆分）时，
   新 VMA 必须通过 `anon_vma_link()` 挂到原来的 anon_vma 上，
   不能只做 `new_vma->anon_vma = vma->anon_vma`。
4. `mm_munmap()` 删除整个 VMA、`mm_destroy()` 释放 VMA 前，调用
   `unlink_anon_vmas(vma)`。
5. 合并两个已经有映射页的 VMA 属于难点；M5 先保持简单：
   要么只合并没有映射页的 VMA，要么明确把页的 `mapping` 统一到存活 VMA 的 anon_vma。

### 3.5 验证

- 先跑 `make test-m4`，确认 VMA 生命周期改动没有破坏 M4。
- 再跑 `make test-m5`，观察 `fork shared`、`rmap walk` 是否开始有进展。
- 用 ASan 跑一次，重点看 anon_vma 是否泄漏。

---

## 4. `anon_vma_fork(vma, pvma)`

### 作用

把子进程的新 VMA 挂到父 VMA 的 anon_vma 上，让：

```text
page->mapping->vma_list
```

同时包含父 VMA 和子 VMA，`rmap_walk()` 才能找到两个映射。

### 前置条件

- `vma` 是子 VMA；
- `pvma` 是父 VMA；
- `pvma->anon_vma` 一般已经在 `mm_mmap()` 建立。

### 步骤

1. 检查 `vma`、`pvma` 是否为空，空返回 `-EINVAL`。
2. 取父 anon_vma：

```c
struct anon_vma *av = pvma->anon_vma;
```

3. 如果 `av == NULL`：

```text
说明父 VMA 是历史遗留或创建时没建 anon_vma。
此时可以创建一个 av，并把 pvma 也挂进去；
M5 更推荐在 mm_mmap() 就保证非空。
```

4. 如果 `vma` 是从父 VMA 复制出来的，先清空继承来的
   `vma->anon_vma` / `vma->vm_anon_next`，避免挂到旧链表。
5. 子 VMA 挂到父 anon_vma。如果已经实现 `anon_vma_link()`，
   这一步直接调用：
   ```c
   anon_vma_link(vma, av);
   ```
   它内部会做 `av->refcount++` 和头插。
6. 不要再额外 `av->refcount++` 或重复插入 `vma_list`。
7. 返回 0。

### 常见错误

- 只设置 `vma->anon_vma`，忘记把子 VMA 挂进 `vma_list`：`rmap_walk()` 只能找到一个映射。
- 忘记 `av->refcount++`：销毁时提前 free anon_vma。
- 把子 VMA 挂到父 VMA 的 `vm_next` 上：那是 mm 的 VMA 链表，不是 anon_vma 的链表。

### 测试对应

`test_rmap_walk()` 期望：

```text
parent vma @ 0x400000
child  vma @ 0x400000
rmap_walk(page) 找到 2 条记录
```

---

## 5. `page_add_anon_rmap()`

### 作用

把一个已经存在的匿名页登记为“被某个 VMA/地址映射”。

### 关键点

M5 的第一个映射来自 `pmm_alloc_pages()`，此时：

```text
refcount = 1
mapcount = 0
```

所以第一次 `page_add_new_anon_rmap()` 只需要把 `mapcount` 从 0 变成 1，
**不要再 get_page()**，否则初始 refcount 会变成 2，后面测试的计数全错。

### 步骤

1. `page`、`vma` 为空直接返回。
2. 如果 `vma->anon_vma == NULL`，先建立 anon_vma（或在 `mm_mmap()` 保证）。
3. 如果 `page->mapping == NULL`：

```c
page->mapping = vma->anon_vma;
page->index = vma->vm_pgoff +
              ((address - vma->vm_start) >> PAGE_SHIFT);
```

4. 如果 `page->mapping != NULL`，检查它是否等于 `vma->anon_vma`：

```text
不相等说明同一个页被挂到了两个 anon_vma，M5 不支持。
```

5. `page->mapcount++`。
6. `compound` 参数忽略。

### 示意代码

```c
void page_add_anon_rmap(struct page *page, struct vm_area_struct *vma,
                        unsigned long address, bool compound)
{
    (void)compound;

    if (!page || !vma || !vma->anon_vma)
        return;

    if (!page->mapping) {
        page->mapping = vma->anon_vma;
        page->index = vma->vm_pgoff +
                      ((address - vma->vm_start) >> PAGE_SHIFT);
    }

    page->mapcount++;
}
```

### 为什么这里不 get_page

因为 `pmm_alloc_pages()` 返回的页已经带有 `refcount = 1`，这 1 个引用就代表
“当前这个新映射”。如果这里再 `get_page()`，就会变成 2。

对于“把已有页再映射到另一个 VMA”的情况，调用者需要自己 `get_page()`；
M5 的 fork 路径统一走 `page_dup_rmap()`。

---

## 6. `page_add_new_anon_rmap()`

### 作用

专门用于“刚分配的新匿名页第一次建立映射”。

### 步骤

1. 新页来自 `pmm_alloc_pages(0)`，已经 `refcount = 1`。
2. 设置 `mapping/index`，并 `mapcount = 1`。
3. 直接调用 `page_add_anon_rmap()` 即可：

```c
void page_add_new_anon_rmap(struct page *page, struct vm_area_struct *vma,
                            unsigned long address, bool compound)
{
    page_add_anon_rmap(page, vma, address, compound);
}
```

### 调用位置

只在 `mm_access()` 的**硬缺页**路径调用：

```text
pmm_alloc_pages()
    -> page->data = calloc(1, PAGE_SIZE)
    -> page_add_new_anon_rmap()
    -> mm_map() 写 PTE
```

### 常见错误

- 忘记分配 `page->data`，后面 COW 复制时 `page_address(page)` 是 NULL。
- 在 `page_add_new_anon_rmap()` 里又 `get_page()`，导致 refcount 从 1 变 2。

---

## 7. `page_dup_rmap()`

### 作用

fork 时子进程复制了一个 PTE，让同一个数据页多了一个映射。

### 步骤

1. `page` 为空返回。
2. `get_page(page)`：新增一个引用。
3. `page->mapcount++`：新增一个 PTE 映射。
4. `compound` 忽略。

### 示意代码

```c
void page_dup_rmap(struct page *page, bool compound)
{
    (void)compound;

    if (!page)
        return;

    get_page(page);
    page->mapcount++;
}
```

### 和 Linux 的差异

Linux 5.15 的 `page_dup_rmap()` 主要增加 `_mapcount`，引用计数通常由
`get_page()` 在复制 PTE 的调用点完成。tiny-mm 为了简单，把两者放在一起。

### 测试对应

`test_fork_shared()`：

```text
fork 前：refcount = 1, mapcount = 1
fork 后：refcount = 2, mapcount = 2
```

---

## 8. `page_remove_rmap()`

### 作用

清除一个 PTE 时，撤销这个映射。

### 步骤

1. `page` 为空返回。
2. `page->mapcount <= 0` 说明计数已经错了，直接返回（或加断言）。
3. `page->mapcount--`。
4. `put_page(page)`：减少一个引用；最后一个引用会释放 `data` 并归还 pmm。

### 示意代码

```c
void page_remove_rmap(struct page *page, bool compound)
{
    (void)compound;

    if (!page || page->mapcount <= 0)
        return;

    page->mapcount--;
    put_page(page);
}
```

### 调用位置

| 场景 | 调用 |
|---|---|
| `mm_munmap()` 清 PTE 后 | `page_remove_rmap(page, false)` |
| `mm_destroy()` 遍历 PTE 时 | `page_remove_rmap(page, false)` |
| `do_wp_page()` 替换旧页后 | `page_remove_rmap(old, false)` |

### 常见错误

- 用 `pmm_free_pages(page, 0)` 代替 `page_remove_rmap()`：共享页会被提前释放，父进程 PTE 变悬空。
- 先 `put_page()` 再 `mapcount--`：如果 `put_page()` 把页释放了，后面访问 `page->mapcount` 是 UAF。
- `mapcount` 已经为 0 还继续减：计数下溢。

---

## 9. `rmap_walk(page, rwc)`

### 作用

遍历所有映射了 `page` 的 `(vma, vaddr)`，每找到一个就调用：

```c
rwc->rmap_one(page, vma, addr, rwc->arg)
```

### 数据结构关系

```text
page->mapping
    -> struct anon_vma
        -> vma_list
            -> parent VMA (vm_anon_next)
            -> child  VMA (vm_anon_next)
```

### 步骤

1. 检查 `page`、`rwc`、`rwc->rmap_one`；空则返回。
2. 取 `av = page->mapping`；空说明不是匿名页，返回。
3. 从 `av->vma_list` 开始遍历。
4. 对每个 `vma`：
   - 先保存 `next = vma->vm_anon_next`，防止回调删除 VMA；
   - 如果 `rwc->invalid_vma` 非空且返回 true，跳过；
   - `addr = vma_address(page, vma)`；
   - `addr == (unsigned long)-EFAULT`，跳过；
   - 调用 `rwc->rmap_one(page, vma, addr, rwc->arg)`；
   - 返回 `false` 表示停止遍历，直接 `break`；
   - 如果 `rwc->done` 非空且返回非 0，停止。
5. 继续 `vma = next`。

### 示意代码

```c
void rmap_walk(struct page *page, struct rmap_walk_control *rwc)
{
    struct anon_vma *av;
    struct vm_area_struct *vma;
    struct vm_area_struct *next;

    if (!page || !rwc || !rwc->rmap_one)
        return;

    av = page->mapping;
    if (!av)
        return;

    for (vma = av->vma_list; vma; vma = next) {
        unsigned long addr;

        /* 回调可能删除当前 VMA，先保存 next。 */
        next = vma->vm_anon_next;

        if (rwc->invalid_vma && rwc->invalid_vma(vma, rwc->arg))
            continue;

        addr = vma_address(page, vma);
        if (addr == (unsigned long)-EFAULT)
            continue;

        if (!rwc->rmap_one(page, vma, addr, rwc->arg))
            break;

        if (rwc->done && rwc->done(page))
            break;
    }
}
```

### 测试对应

`test_rmap_walk()`：

```text
parent VMA 和 child VMA 都映射 0x400000
ctx.count == 2
ctx.vaddr[0] == 0x400000
ctx.vaddr[1] == 0x400000
```

---

## 10. `dup_mm(oldmm)`

这是 M5 最复杂的函数，建议分 4 个阶段写。

### 阶段 1：创建子 mm

```c
struct mm_struct *newmm = mm_create();
if (!newmm)
    return NULL;
```

`mm_create()` 已经会：

```text
分配 PGD 页
mm_users = 1
mm_count = 1
```

### 阶段 2：复制 VMA 链表

遍历 `oldmm->vma_list`：

```c
for (old_vma = oldmm->vma_list; old_vma; old_vma = old_vma->vm_next) {
    struct vm_area_struct *new_vma = calloc(1, sizeof(*new_vma));

    if (!new_vma)
        goto fail;

    new_vma->vm_start = old_vma->vm_start;
    new_vma->vm_end = old_vma->vm_end;
    new_vma->vm_flags = old_vma->vm_flags;
    new_vma->vm_pgoff = old_vma->vm_pgoff;
    new_vma->vm_mm = newmm;
    new_vma->vm_next = NULL;
    new_vma->vm_anon_next = NULL;

    /* 挂到 newmm 的 VMA 链表尾部 */
    ...
}
```

注意：

- 子 VMA 的 `vm_flags` 保留父权限（例如可写）；
- 但子 PTE 必须清 `PTE_WRITE`，这样写访问才会触发 COW；
- `vm_anon_next` 先清空，后面由 `anon_vma_fork()` 挂。

### 阶段 3：建立 anon_vma 关系

对每个子 VMA：

```c
if (anon_vma_fork(new_vma, old_vma) != 0)
    goto fail;
```

这会让父/子 VMA 都出现在同一个 `anon_vma->vma_list` 中。

### 阶段 4：复制 PTE

按 VMA 区间逐页复制：

```c
for (old_vma = oldmm->vma_list; old_vma; old_vma = old_vma->vm_next) {
    unsigned long vaddr;

    for (vaddr = old_vma->vm_start;
         vaddr < old_vma->vm_end;
         vaddr += PAGE_SIZE) {
        struct page *page = mm_translate(oldmm, vaddr, 0);
        unsigned long prot;

        if (!page)
            continue;   /* 这个地址还没有缺页，不需要复制 PTE */

        prot = old_vma->vm_flags & ~VM_WRITE;  /* 子 PTE 只读 */
        if (mm_map(newmm, vaddr, page, prot) != 0)
            goto fail;

        page_dup_rmap(page, false);
    }
}
```

关键：

1. 只复制**已经存在 PTE** 的地址；没缺页的地址保持为空。
2. 子 PTE 用 `vm_flags & ~VM_WRITE`，即只读。
3. `mm_map()` 先写 PTE，成功后再 `page_dup_rmap()`。
4. `page_dup_rmap()` 让 `refcount++`、`mapcount++`。

### 失败处理

`fail:` 标签里：

```c
mm_destroy(newmm);
return NULL;
```

前提是 `mm_destroy()` 已经能正确处理“部分建立的子 mm”：

- 已建立 PTE 的数据页要 `page_remove_rmap()`；
- 没建立的 VMA/anon_vma 要释放。

### 测试对应

`test_fork_shared()`：

```text
page->refcount == 2
page_mapcount(page) == 2
mm_translate(child, 0x400000, READ) == page
```

`test_mm_users()`：

```text
child->mm_users == 1
child->mm_count == 1
parent->mm_users == 1
parent->mm_count == 1
```

---

## 11. `mm_access()` 接入 COW

M5 的 `mm_access()` 要比 M4 多判断“PTE 存在但不可写”。

### 步骤

1. `vma = find_vma(mm, addr)`。
2. 检查 `addr` 是否落在 VMA 内：

```c
if (!vma || addr < vma->vm_start || addr >= vma->vm_end)
    return NULL;
```

3. 权限检查：

```c
if (!(vma->vm_flags & access))
    return NULL;
```

4. 先尝试正常翻译：

```c
page = mm_translate(mm, addr, access);
if (page)
    return page;
```

5. 如果是写访问，检查是否“PTE 存在但只读”：

```c
if (access & MM_ACCESS_WRITE) {
    struct page *old = mm_translate(mm, addr, 0);

    if (old) {
        struct vm_fault vmf = {
            .vma = vma,
            .address = addr,
            .pgoff = vma->vm_pgoff +
                     ((addr - vma->vm_start) >> PAGE_SHIFT),
            .flags = FAULT_FLAG_WRITE,
        };

        if (do_wp_page(&vmf) != 0)
            return NULL;

        return mm_translate(mm, addr, MM_ACCESS_WRITE);
    }
}
```

6. 没有 PTE，走硬缺页：

```c
page = pmm_alloc_pages(0);
if (!page)
    return NULL;

page->data = calloc(1, PAGE_SIZE);
if (!page->data) {
    pmm_free_pages(page, 0);
    return NULL;
}

page_add_new_anon_rmap(page, vma, addr, false);

if (mm_map(mm, addr, page, vma->vm_flags) != 0) {
    page_remove_rmap(page, false);
    return NULL;
}

return page;
```

### 为什么先 `mm_translate(..., 0)`

`mm_translate(mm, addr, MM_ACCESS_WRITE)` 在 PTE 只读时会返回 NULL，
无法区分：

```text
PTE 根本不存在
PTE 存在但只读
```

用 `mm_translate(mm, addr, 0)` 可以判断“PTE 存在”，再决定是否 COW。

### 测试对应

`test_cow()`：

```text
parent 先读，page_address 有内容 "parent"
child dup_mm 后写 0x400000
mm_access(child, WRITE) 返回新页
新旧页内容独立
旧页 refcount 1，新页 refcount 1
```

---

## 12. `do_wp_page(vmf)`

### 作用

把“共享的只读页”复制成“当前进程私有的可写页”。

### 前置条件

- `vmf->vma` 非空；
- `vmf->address` 已在 VMA 内；
- 调用前已经确认当前 PTE 存在但不可写；
- `vmf->flags` 含 `FAULT_FLAG_WRITE`。

### 步骤

1. 取 `mm = vmf->vma->vm_mm`，`addr = vmf->address`。
2. 取旧页：

```c
old = mm_translate(mm, addr, 0);
if (!old)
    return -EFAULT;
```

3. 如果 `old->refcount == 1`：

```text
没有其他进程共享，不需要复制。
直接把当前 PTE 改成可写即可。
```

做法：

```c
mm_unmap(mm, addr);
mm_map(mm, addr, old, vmf->vma->vm_flags);
return 0;
```

4. 如果 `old->refcount > 1`，分配新页：

```c
new = pmm_alloc_pages(0);
if (!new)
    return -ENOMEM;

new->data = calloc(1, PAGE_SIZE);
if (!new->data) {
    pmm_free_pages(new, 0);
    return -ENOMEM;
}
```

5. 复制内容：

```c
if (old->data)
    memcpy(new->data, old->data, PAGE_SIZE);
```

没有旧内容时，`calloc` 已经保证新页是 0。

6. 给新页建立 rmap：

```c
page_add_new_anon_rmap(new, vmf->vma, addr, false);
```

此时新页：

```text
refcount = 1
mapcount = 1
mapping  = vma->anon_vma
```

7. 替换 PTE：

```c
mm_unmap(mm, addr);
if (mm_map(mm, addr, new, vmf->vma->vm_flags) != 0) {
    page_remove_rmap(new, false);
    return -ENOMEM;
}
```

8. 撤销旧页这次映射：

```c
page_remove_rmap(old, false);
```

9. 返回 0。

### 为什么先 `mm_unmap()` 再 `mm_map()`

M3 的 `mm_map()` 对已存在的 PTE 返回 `-EEXIST`，所以必须先清除旧 PTE。
单线程 M5 里这两步之间没有并发问题。

### 常见错误

- 忘记 `page_remove_rmap(old)`：父页 refcount 永远不降。
- 忘记复制 `old->data`：COW 后内容丢失。
- 新页没有 `page_add_new_anon_rmap()`：新页 mapping/mapcount 为空，后续 rmap 找不到。
- 子 PTE 仍然可写：fork 后写会直接改共享页，COW 永远不触发。

---

## 13. `mm_munmap()` 的共享页回收

M4 的 `mm_munmap()` 现在是：

```c
mm_unmap(mm, vaddr);
pmm_free_pages(page, 0);
```

M5 必须改成：

```c
mm_unmap(mm, vaddr);
page_remove_rmap(page, false);
```

### 步骤

1. 找到与 `[addr, addr+len)` 相交的 VMA。
2. 对区间内每个地址：
   1. `page = mm_translate(mm, vaddr, 0)`；
   2. 如果 `page == NULL`，跳过（这个地址没有缺页）；
   3. `mm_unmap(mm, vaddr)` 清 PTE；
   4. `page_remove_rmap(page, false)` 减 mapcount/refcount。
3. 处理 VMA 删除/拆分：

```text
整个 VMA 被覆盖 -> free(vma)
只裁掉左边   -> vma->vm_start = end
只裁掉右边   -> vma->vm_end = addr
中间挖洞     -> 新建右侧 VMA
```

4. 被删除的 VMA 要从 `anon_vma->vma_list` 摘掉，并减少 anon_vma 引用。
5. 不要释放 PTE 页；PTE 页留给 `mm_destroy()`。
6. 不要直接 `pmm_free_pages(page, 0)`；数据页由 `page_remove_rmap()` 的 `put_page()` 管理。

### 测试对应

`test_shared_munmap()`：

```text
child unmap 后 page->refcount == 1
child 再访问返回 NULL
parent 仍然能翻译到同一个 page
parent 最后 unmap 后数据页才归还
```

---

## 14. `mm_destroy()` 的共享页回收

`mm_destroy()` 现在直接：

```c
if (mm->owns_anon_pages)
    pmm_free_pages(page, 0);
```

M5 必须改成：

```c
page_remove_rmap(page, false);
```

### 步骤

1. 遍历 PGD。
2. 对每个 present PGD entry，找到 PTE 页。
3. 遍历 PTE 页的所有 entry。
4. 对每个 present PTE：

```c
page = pfn_to_page(pte_pfn(pt->entries[i]));
page_remove_rmap(page, false);
```

5. 释放 PTE 页：

```c
pgtable_free_page(pte_page);
```

6. 释放 PGD 页：

```c
pgtable_free_page(mm->pgd_page);
```

7. 释放 VMA 链表。
8. 从 `anon_vma->vma_list` 摘除 VMA，减少 `anon_vma->refcount`；最后一个引用释放 anon_vma。
9. `free(mm)`。

### 顺序建议

```text
先在 PTE 上 page_remove_rmap()
再 pgtable_free_page(PTE)
再 pgtable_free_page(PGD)
最后 free(VMA) / free(anon_vma) / free(mm)
```

原因：`page_remove_rmap()` 可能通过 `put_page()` 释放数据页；
页表页和数据页是两类页，不能混用 `put_page()` / `pgtable_free_page()`。

### 和 M3/M4 的兼容

M3/M4 里通过 `mm_map()` 手工映射的数据页没有建立 rmap，`mapcount == 0`。
`mm_destroy()` 对它们调用 `page_remove_rmap()` 会直接返回，不会误释放；
只有 M5 `mm_access()` 登记的匿名页才有 `mapcount > 0`。

### 常见错误

- 对数据页调用 `pgtable_free_page()`；
- 对页表页调用 `put_page()`；
- 直接 `pmm_free_pages()` 共享页，导致父进程 UAF；
- `mm_destroy()` 后没有释放 `mm->vma_list` 和 anon_vma。

---

## 15. `mmput()` / `mmdrop()`

这两个函数已经实现，但 M5 测试会检查 `mm_users/mm_count`，需要知道语义：

```text
mm_users：有多少个“用户”共享这个 mm（线程/进程）
mm_count：mm 结构本身被多少地方引用
```

### `mmput(mm)`

```c
if (mm->mm_users > 0)
    mm->mm_users--;

if (mm->mm_users == 0)
    mmdrop(mm);
```

### `mmdrop(mm)`

```c
if (mm->mm_count > 0)
    mm->mm_count--;

if (mm->mm_count == 0)
    mm_destroy(mm);
```

### 测试对应

`test_mm_users()`：

```text
parent mm_users = 1, mm_count = 1
mmget -> mm_users = 2
mmput -> mm_users = 1
dup_mm -> child 自己 mm_users=1, mm_count=1
parent 不变
```

注意：`dup_mm()` 是新建一个 mm，不是给 parent `mmget()`。

---

## 16. `get_page()` / `put_page()`

### `get_page(page)`

```c
page->refcount++;
```

只增加引用，不改 `mapcount`。

### `put_page(page)`

```c
if (page->refcount > 1) {
    page->refcount--;
    return;
}

/*
 * 最后一个引用：page 仍然保持 refcount == 1 再归还。
 * pcp_free_pages() 要求 PAGE_ALLOCATED 且 refcount == 1。
 */
free(page->data);
page->data = NULL;
page->mapcount = 0;
page->mapping = NULL;
page->index = 0;
pmm_free_pages(page, 0);
```

### 使用规则

| 场景 | 用法 |
|---|---|
| fork 共享 PTE | `get_page()` + `mapcount++`（或 `page_dup_rmap()`） |
| 清除 PTE | `page_remove_rmap()`，内部 `put_page()` |
| 新页第一次映射 | 不 `get_page()`，`mapcount++` |
| 页表页 | 不用 `put_page()`，用 `pgtable_free_page()` |

### 常见错误

- 新页 `page_add_new_anon_rmap()` 后再 `get_page()`：refcount 多 1。
- `put_page()` 先把 refcount 减到 0，再调用 `pmm_free_pages()`：
  pcp 会以“页不处于已分配态”拒绝，表现为页泄漏、`pmm_free_count()` 少 1。
- `put_page()` 后再访问 `page->mapcount`：可能已经 free。
- 共享页 unmap 时直接 `pmm_free_pages()`：父进程 PTE 悬空。

---

## 17. 测试与函数对照表

| 测试 | 主要验证 | 涉及函数 |
|---|---|---|
| `init` | `mm_users/mm_count` 初始值 | `mm_create` |
| `page fields` | 新页字段初值 | `pmm_alloc_pages` |
| `vma address` | `vma_address` 公式 | `vma_address` |
| `fork shared` | fork 共享页计数 | `dup_mm`、`anon_vma_fork`、`page_dup_rmap` |
| `rmap walk` | 反查两个 VMA | `rmap_walk`、`anon_vma_fork` |
| `cow` | 写时复制内容独立 | `do_wp_page`、`page_add_new_anon_rmap` |
| `shared munmap` | 共享页延迟释放 | `mm_munmap`、`page_remove_rmap` |
| `mapcount` | mapcount 随 fork/COW 变化 | `page_dup_rmap`、`page_remove_rmap` |
| `mm users` | mm 生命周期计数 | `dup_mm`、`mmget/mmput` |

---

## 18. 推荐调试方法

### 1. 单步跑 fork

```bash
make debug-m5
gdb build-debug/test_rmap
```

断点建议：

```text
break dup_mm
break anon_vma_fork
break page_dup_rmap
break do_wp_page
```

在 `test_fork_shared()` 里观察：

```text
page->refcount
page->mapcount
page->mapping
parent->vma_list->anon_vma
child->vma_list->anon_vma
```

### 2. 单步跑 COW

在 `test_cow()` 里观察：

```text
old page 的 data 内容
new page 的 data 内容
old page->refcount / mapcount
new page->refcount / mapcount
```

期望：

```text
COW 前：old ref=2, map=2
COW 后：old ref=1, map=1
       new ref=1, map=1
```

### 3. 先只跑单个测试

可以临时在 `main()` 里注释其他 `run_test()`，或直接用 gdb：

```bash
gdb build-debug/test_rmap
(gdb) break test_fork_shared
(gdb) run
```

---

## 19. 最后检查清单

实现完后逐项确认：

```text
[ ] __anon_vma_prepare() / anon_vma_link() / unlink_anon_vmas() 已实现
[ ] mm_mmap() 调用 anon_vma_prepare()，失败路径不泄漏 VMA/anon_vma
[ ] VMA 合并、拆分、munmap、destroy 正确 link/unlink anon_vma
[ ] mm_mmap() 的匿名 VMA 有 anon_vma
[ ] page_add_new_anon_rmap() 不会把 refcount 从 1 变 2
[ ] fork 后 child PTE 是只读的
[ ] page_dup_rmap() 同时增加 refcount 和 mapcount
[ ] page_remove_rmap() 同时减少 mapcount 和 refcount
[ ] COW 复制了 4KB 内容
[ ] COW 后旧页和新页的计数正确
[ ] mm_munmap() 不再直接 pmm_free_pages()
[ ] mm_destroy() 不再直接 pmm_free_pages()
[ ] 页表页使用 pgtable_free_page()
[ ] 数据页使用 put_page()
[ ] VMA 和 anon_vma 没有泄漏
[ ] make test-m5 9/9
```

---

## 20. 一句话总结

M5 的主线可以压缩成一句话：

> **每个数据页有一个 refcount 和一个 mapcount；fork 让两者加一，COW 让旧页两者减一、新页从 1 开始，unmap/destroy 通过 page_remove_rmap 走到 put_page，最后一个引用才真正归还 pmm。**

先把 `page_add/page_dup/page_remove` 三个计数函数写对，再写 `dup_mm` 和 `do_wp_page`，最后改 `mm_munmap/mm_destroy`，会比直接写 COW 容易很多。
