# tiny-mm

这是一个用户态 C 项目，用自己实现的“小内存管理器”把 Linux 内存管理的主线串起来：

```text
mm_struct → VMA → 页表/PTE → PFN → struct page
                                  ├→ paddr
                                  ├→ zone → pg_data_t
                                  └→ rmap → 所有 VMA
```

项目按**阶段文档 + 模块代码**组织：

- **代码路径固定**：`include/`、`src/`、`tests/`；
- **每个阶段只加文档和验收**：`docs/m0-*.md`、`docs/m1-*.md`；
- 不按 M0/M1 复制源码，避免后面 M2/M3 出现多份 `pmm.c`。

---

## 当前进度

| 阶段 | 状态 | 入口 |
|---|---|---|
| M0 工具链/测试框架 | ✅ 已搭好 | [docs/m0-toolchain.md](docs/m0-toolchain.md) |
| M1 物理页模型 | ✅ 已完成（56a96a7） | [docs/m1-physical-pages.md](docs/m1-physical-pages.md) |
| M2 buddy/pcp | ✅ M2a 完成（11/11）；✅ M2b 完成（9/9）；✅ M2c 完成（20/20） | [docs/m2-buddy.md](docs/m2-buddy.md) · [docs/m2b-pcp.md](docs/m2b-pcp.md) · [docs/m2c-pmm-integration.md](docs/m2c-pmm-integration.md) |
| M2d 水位/回收标记 | ✅ 已完成（7/7） | [docs/m2d-watermark.md](docs/m2d-watermark.md) |
| M3 页表/TLB | ✅ 已完成（10/10） | [docs/m3-pgtable.md](docs/m3-pgtable.md) |
| M4 VMA/缺页 | ✅ 已完成（10/10） | [docs/m4-vma.md](docs/m4-vma.md) |
| M5 rmap/COW | 🚧 脚手架（3/9） | [docs/m5-rmap-cow.md](docs/m5-rmap-cow.md) |

> M1 已完成（历史）：原 `make test` 的 11 个 bitmap 测试已由 M2c 验收替代。
>
> M2a buddy 已完成：`make test-m2` 11 个测试全部通过。
>
> M2b pcp 已完成：`make test-m2b` 9 个测试全部通过。
>
> M2c pmm 集成已完成：order 0 走 pcp、order > 0 走 buddy，`make test-m2c` 20 个测试全部通过。
>
> M2d 水位/回收标记已完成：`make test-m2d` 7 个测试全部通过；M2c 回归保持 20/20。
>
> M2 复盘文档：[docs/m2-review.md](docs/m2-review.md)。
>
> M3 两级页表已完成：`pgtable_walk`、map/unmap/protect/translate、read/write/exec 权限和 TLB flush 计数都实现了；`make test-m3` 10 个测试全部通过。
>
> M4 VMA/缺页已完成：`mm_mmap`/`mm_munmap`/`mm_mprotect`/`mm_access` 与惰性缺页都实现了；`make test-m4` 10 个测试全部通过，已加入 `make test-all`。
>
> M5 rmap/COW 脚手架已搭好：`struct anon_vma`、`vma_address()` 和 fork/COW API 已声明；
> 另外提供了 Linux 风格的 `anon_vma_prepare()` inline 快路径骨架，
> 并修正了 `put_page()` 的 pmm 归还原语；`__anon_vma_prepare`、`anon_vma_link`、
> `unlink_anon_vmas`、`rmap_walk`、`page_*_rmap`、`dup_mm`、`do_wp_page` 仍待实现。
> `make test-m5` 当前 3/9。

---

## 目录

```text
tiny_mm/
├── README.md                       # 本页：总入口
├── docs/
│   ├── m0-toolchain.md             # M0：编译、测试、ASan
│   ├── m1-physical-pages.md        # M1：page/PFN/paddr/zone/pg_data
│   ├── m2-buddy.md                 # M2a：buddy split/merge、11 个测试
│   ├── m2b-pcp.md                  # M2b：pcp refill/high/drain、9 个测试
│   ├── m2c-pmm-integration.md      # M2c：pmm 接入 buddy + pcp
│   ├── m2d-watermark.md            # M2d：水位/回收标记
│   ├── m2-review.md                # M2 学习复盘：buddy → pcp → pmm → 水位
│   ├── m3-pgtable.md               # M3：两级页表 + TLB
│   ├── m4-vma.md                   # M4：VMA + 缺页
│   ├── m5-rmap-cow.md              # M5：rmap + COW + fork
│   ├── tiny_mm_learning_framework.md # M0–M9 完整框架
│   └── memory_capstone_tiny_mm.md  # 最初的项目方案
├── include/
│   ├── tmm.h                       # 数据结构与 API
│   ├── buddy.h                     # M2a buddy 数据结构/API
│   ├── pcp.h                       # M2b pcp 数据结构/API
│   ├── pgtable.h                   # M3 页表数据结构/API
│   ├── vma.h                       # M4 VMA 数据结构/API
│   └── rmap.h                      # M5 rmap/COW 数据结构/API
├── src/
│   ├── pmm.c                       # M2c + M2d：buddy/pcp 与水位/回收标记
│   ├── pgtable.c                   # M3：两级页表（已完成）
│   ├── vma.c                       # M4：VMA + 缺页（已完成）
│   ├── rmap.c                      # M5：rmap + COW + fork（脚手架）
│   ├── buddy.c                     # M2a buddy（已完成）
│   └── pcp.c                       # M2b pcp（已完成）
├── tests/
│   ├── test_runner.h               # M1 测试 runner
│   ├── test_pmm.c                  # M2c 的 20 个验收测试
│   ├── test_watermark.c            # M2d 的 7 个水位测试
│   ├── test_pgtable.c              # M3 的 10 个页表/TLB 测试
│   ├── test_vma.c                  # M4 的 10 个 VMA/缺页测试
│   ├── test_rmap.c                 # M5 的 9 个 rmap/COW 测试
│   ├── test_runner_buddy.h         # M2a 测试 runner
│   ├── test_buddy.c                # M2a 的 11 个验收测试
│   ├── test_runner_pcp.h           # M2b 测试 runner
│   └── test_pcp.c                  # M2b 的 9 个验收测试
├── reports/
│   ├── M1.md                       # M1 阶段报告模板
│   ├── M2.md                       # M2a 阶段报告
│   ├── M2b.md                      # M2b 阶段报告
│   ├── M2c.md                      # M2c 阶段报告
│   ├── M2d.md                      # M2d 阶段报告
│   ├── M3.md                       # M3 阶段报告
│   ├── M4.md                       # M4 阶段报告
│   └── M5.md                       # M5 阶段报告脚手架
├── Makefile
└── .gitignore
```

---

## 快速开始

```bash
cd linux_learning/kernel_learning_map/memory/tiny_mm
make
make test        # M2c，20/20 通过
make test-m2c    # 同上，M2c 集成
make test-m2d    # M2d 水位/回收标记，7/7 通过
make test-m2     # M2a，11/11 通过
make test-m2b    # M2b，9/9 通过
make test-m3     # M3 两级页表，10/10 通过
make test-m4     # M4 VMA/缺页，10/10 通过
make test-m5     # M5 rmap/COW 脚手架，3/9
make test-all    # M2c + M2d + M3 + M4 + M2a + M2b
```

默认带 ASan/UBSan。没有 sanitizer 的环境：

```bash
make clean
make SAN= test
```

M2c 的预期输出：

```text
[PASS] init
[PASS] alloc/free
[PASS] pfn/page roundtrip
[PASS] pfn/paddr roundtrip
[PASS] exhaust
[PASS] double free
[PASS] wrong order
[PASS] order supported
[PASS] zone
[PASS] pgdat
[PASS] random stress
[PASS] free order mismatch
[PASS] high order merge
[PASS] double free high order
[PASS] order0 pcp hit
[PASS] fragmentation
[PASS] exhaust high order
[PASS] order limit
[PASS] high order drains pcp
[PASS] random stress all orders
---------------------------------
all tests passed
```

---

## VS Code 调试

仓库根目录的 `.vscode/launch.json` 已经加了 tiny-mm 的 gdb 配置：

- `tiny-mm: debug M2b pcp`
- `tiny-mm: debug M2 buddy`
- `tiny-mm: debug M2c pmm`（原 M1 调试配置）
- `tiny-mm: debug M2d watermark`
- `tiny-mm: debug M3 pgtable`
- `tiny-mm: debug M4 vma`

使用方式：

1. 安装 VS Code 的 **C/C++** 扩展；
2. 打开对应阶段源码打断点，例如 `src/buddy.c` 的 `buddy_alloc()`、`src/vma.c` 的 `find_vma()`；
3. 按 `F5`，选择对应的 `tiny-mm: debug ...` 配置；
4. 启动前会自动执行对应的 debug 构建任务。

调试构建使用独立的 `build-debug/`，并且**关闭 ASan/UBSan**，避免 sanitizer 干扰 gdb：

```text
CFLAGS  = -O0 -g
SAN     =
program = build-debug/test_buddy
```

手动构建：

```bash
make debug-m2b
# 或
make debug-m2
# 或
make debug-m2c
# 或
make debug-m2d
# 或
make debug-m3
# 或
make debug-m4
```

普通的 `make test` / `make test-m2` 仍然使用 `build/` 和 sanitizer，两者互不覆盖。

如果 `gdb` 不在 `/usr/bin/gdb`，修改 `.vscode/launch.json` 里的 `miDebuggerPath`。

---

## M1：物理页模型（历史阶段）

M1 已完成并保留说明；当前 `src/pmm.c` 已经进入 M2c，`make test` 现在跑的是 M2c 验收，不再是 M1 bitmap 版本。

M1 负责：

- `page_to_pfn()` / `pfn_to_page()`
- `pfn_to_phys()` / `phys_to_pfn()`
- zone/pgdat/page_to_nid
- 11 个物理页模型验收测试

M1 的历史说明和 bitmap 版本语义：

- [docs/m1-physical-pages.md](docs/m1-physical-pages.md)
- 历史报告：[reports/M1.md](reports/M1.md)

M2c 已完成：测试里的 order-0 free 断言已从 `is_free=true` 改成 `PAGE_IN_PCP`。

---

## M2a：buddy 已完成

M2a 当时先做成独立模块，不改 M1 的 `pmm.c`（M2c 才正式接入 pmm）：

- `include/buddy.h`：`free_area`、`struct buddy`、API；
- `src/buddy.c`：`buddy_init()`/`buddy_check()`/`buddy_alloc()`/`buddy_free()` 已实现；
- `tests/test_buddy.c`：11 个测试，当前全部通过。

运行：

```bash
make test-m2
```

预期：

```text
[PASS] init
[PASS] alloc order 0
...
[PASS] random stress

all tests passed
```

详细 split/merge 步骤、测试表、bug 注入和 Linux 对照：

- [docs/m2-buddy.md](docs/m2-buddy.md)

填 [reports/M2.md](reports/M2.md)，再做 M2b 的 pcp。

---

## M2b：pcp 已完成

M2b 在 buddy 上加一层 order-0 的 per-CPU page cache：

- `include/pcp.h`：`struct pcp`、API；
- `src/pcp.c`：refill/hit/free/drain 已实现；
- `tests/test_pcp.c`：9 个测试，当前全部通过。

运行：

```bash
make test-m2b
```

预期：

```text
[PASS] init
[PASS] refill
[PASS] pcp hit
[PASS] free to pcp
[PASS] high drain
[PASS] order > 0 bypass
[PASS] explicit drain
[PASS] invalid
[PASS] random stress

all tests passed
```

详细 refill/high/drain 步骤、状态模型、测试表、bug 注入和 Linux 对照：

- [docs/m2b-pcp.md](docs/m2b-pcp.md)

M2b 已完成，报告见 [reports/M2b.md](reports/M2b.md)。

---

## M2c：pmm 集成（已完成）

M2c 把 M1 的 bitmap 分配器切到 buddy + pcp：

- `pmm_init()` / `pmm_exit()`：初始化、drain pcp 后清理；
- `pmm_check()`：检查 buddy + pcp + free_count；
- `pmm_alloc_pages()` / `pmm_free_pages()`：order 0 走 pcp，order > 0 走 buddy；
- 高阶分配前先 drain pcp，避免缓存页挡住连续块；
- `pmm.free_count = buddy.free_count + pcp.count`。

运行：

```bash
make test-m2c
```

当前 20 个测试全部通过。实现说明、状态语义、验收目标：

- [docs/m2c-pmm-integration.md](docs/m2c-pmm-integration.md)

报告见 [reports/M2c.md](reports/M2c.md)。

---

## M2d：水位/回收标记

M2d 在 zone 上增加 min/low/high 水位和回收标记：

- `struct zone` 增加 `watermark[NR_WMARK]`、`reclaim_needed`、`reclaim_wakeups`；
- `pmm_watermark_free()` 只统计 buddy 空闲页，不包含 pcp；
- `pmm_watermark_ok(order, mark)` 按 order 计算需要页数；
- `pmm_update_reclaim_state()` 实现 low 置位、high 清零和滞回；
- 普通分配受 `WMARK_MIN` 限制，`PMM_ALLOC_HARD` 允许使用预留；
- 高阶分配前 drain pcp，避免缓存页挡住连续块。

运行：

```bash
make test-m2d
```

当前 7 个测试全部通过：

```text
[PASS] init
[PASS] watermark order
[PASS] pcp not counted
[PASS] hard uses reserve
[PASS] low marks reclaim
[PASS] high clears reclaim
[PASS] min blocks alloc

all tests passed
```

设计说明和 Linux 对照：

- [docs/m2d-watermark.md](docs/m2d-watermark.md)

阶段报告：

- [reports/M2d.md](reports/M2d.md)

---

## M3：两级页表 + TLB（已完成）

M3 把 vaddr 翻译成 page：

```text
30 位虚拟地址：
[ PGD index 9 位 ][ PTE index 9 位 ][ offset 12 位 ]
```

已实现：

- `include/pgtable.h`：`pgd_t`/`pte_t`、`struct pgd_page`/`struct pte_page`/`struct mm_struct`，以及 `PTE_READ/WRITE/EXEC` 权限位；
- `struct page.pgtable`：页表页的 4KB 模拟存储；
- `pgtable_walk(create)`：按需分配 PTE 页；
- `mm_map()` / `mm_unmap()` / `mm_protect()` / `mm_translate()`；
- PTE 修改后的 TLB flush 计数；
- `mm_check()`：遍历 PGD 并校验页表页计数。

运行：

```bash
make test-m3
```

当前 10 个测试全部通过：

```text
[PASS] create/destroy
[PASS] pte encoding
[PASS] unmapped translate
[PASS] map/translate/unmap
[PASS] page table pages
[PASS] permission
[PASS] tlb flush count
[PASS] destroy releases tables
[PASS] random map/unmap
[PASS] error paths
---------------------------------
all tests passed
```

`make test-all` 已包含 M3。设计、验收和 Linux 对照：

- [docs/m3-pgtable.md](docs/m3-pgtable.md)
- [reports/M3.md](reports/M3.md)

---

## M4：VMA + 缺页（已完成）

M4 在 M3 的页表上增加 VMA 层，回答“一段 vaddr 是否映射、以什么权限映射”：

```text
mm_mmap(vaddr, len, prot)   → 建 VMA（惰性，不写 PTE）
mm_access(vaddr, access)    → find_vma → 权限检查 → 缺页分配匿名页
```

已实现：

- `include/vma.h`：`struct vm_area_struct`、VM flags、API 声明；
- `struct mm_struct.vma_list`：有序 VMA 链表头；
- `find_vma`（Linux 语义）/ `mm_mmap` / `mm_munmap` / `mm_mprotect` / `mm_access`；
- `mm_munmap` 先清 PTE 再归还数据页；
- `mm_destroy` 用 `owns_anon_pages` 区分 M4 匿名页与 M3 调用者数据页；
- `mm_mprotect` 支持单 VMA 内部分范围；
- `tests/test_vma.c`：10 个验收测试，当前 10/10 通过。

范围说明：

- `mm_mprotect` 只支持范围落在一个 VMA 内，跨 VMA 批量 mprotect 留到 M5；
- 匿名页目前只分配、不写内容，M5 做 COW 时再补 4KB 内容缓冲区。

运行：

```bash
make test-m4
```

M4 已加入 `test-all`：

```bash
make test-all   # M2c + M2d + M3 + M4 + M2a + M2b
```

设计、验收和 Linux 对照：

- [docs/m4-vma.md](docs/m4-vma.md)
- [reports/M4.md](reports/M4.md)

---

## M5：rmap + COW + fork（脚手架）

M5 在 M4 正向映射之上加反向映射和写时复制：

```text
page → anon_vma → 所有映射它的 (vma, vaddr)
fork → 共享 VMA/PTE，page refcount/mapcount++
写缺页 → COW 复制 4KB 内容，更新新旧页计数
```

已搭好：

- `include/rmap.h`：`struct anon_vma`、`struct rmap_walk_control`、API 声明；
- `anon_vma_prepare()` inline 快路径和 `__anon_vma_prepare()` / `anon_vma_link()` / `unlink_anon_vmas()` 的接口骨架；
- 这些函数的实现和 VMA 生命周期里的调用点都留给你在 M5 里完成；
- `struct page`：`data/mapcount/mapping/index`；
- `struct vm_area_struct`：`anon_vma/vm_anon_next`；
- `struct mm_struct`：`mm_users/mm_count`；
- `vma_address()` 公式；
- `tests/test_rmap.c`：9 个验收测试。

待实现：

- `rmap_walk` / `page_add_anon_rmap` / `page_add_new_anon_rmap` / `page_remove_rmap` / `page_dup_rmap`；
- `anon_vma_fork` / `dup_mm` / `do_wp_page`；
- `mm_access()` 写缺页接入 COW；
- `mm_munmap()`/`mm_destroy()` 的共享页回收。

运行：

```bash
make test-m5
```

M5 暂不加入 `test-all`。理论背景（bin 的技术小屋）：

- [mm2：匿名页反向映射](<../articles/bin的技术小屋/mm2_一步一图带你深入理解 Linux 物理内存管理.md>)（6.1 节）
- [mm13：do_wp_page 写时复制](<../articles/bin的技术小屋/mm13_一文聊透 Linux 缺页异常的处理 —— 图解 Page Faults.md>)（第 9 节）

设计、TODO 和 Linux 对照：

- [docs/m5-rmap-cow.md](docs/m5-rmap-cow.md)
- [docs/m5-rmap-cow-implementation-guide.md](docs/m5-rmap-cow-implementation-guide.md)：逐函数实现步骤
- [docs/m5-rmap-cow-qa.md](docs/m5-rmap-cow-qa.md)：page / VMA / anon_vma / COW 答疑总结
- [reports/M5.md](reports/M5.md)

---

## 文档入口

- [M0：工具链与测试框架](docs/m0-toolchain.md)
- [M1：物理地址模型](docs/m1-physical-pages.md)
- [M2a：buddy 分配器](docs/m2-buddy.md)
- [M2b：pcp](docs/m2b-pcp.md)
- [M2c：pmm 集成](docs/m2c-pmm-integration.md)
- [M2d：水位/回收标记](docs/m2d-watermark.md)
- [M2 学习复盘：buddy → pcp → pmm → 水位](docs/m2-review.md)
- [M3：两级页表 + TLB](docs/m3-pgtable.md)
- [M3 页表与 PFN 问答](docs/m3-pgtable-qa.md)
- [M4：VMA + 缺页](docs/m4-vma.md)
- [M5：rmap + COW + fork](docs/m5-rmap-cow.md)
- [tiny-mm 完整学习框架](docs/tiny_mm_learning_framework.md)
- [最初的项目方案](docs/memory_capstone_tiny_mm.md)

## 规则

1. 先写测试，再写实现；
2. 每实现一个模块，主动注入一个 bug，确认测试能抓住；
3. 不复制 Linux 源码，只对照函数语义；
4. 每完成一个阶段写一份 `reports/Mx.md`；
5. 最后闭卷从 `mmap` 画到 `page`。

> 代码按模块分，阶段按文档分。M2 之后也保持这个原则。
