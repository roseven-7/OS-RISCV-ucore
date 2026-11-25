# Lab4 功能模块一：虚拟内存页操作功能

## [PROMPT]

**任务**：在 `lab4/code/kern/mm/pmm.c` 的 `//LAB4 function1 YOUR CODE` 标记处，实现 `page_insert()` 和 `page_remove()`，完成现有 Sv39 多级页表上的物理页映射建立、更新和撤销，保持页表项、物理页引用计数和 TLB 状态一致。

**操作要求**：你必须在项目中修改实际文件，而不是仅展示代码。保留现有代码，以最小改动补全本模块。仅在上述标记处添加两个函数及必要的 `static` 辅助函数；不得修改已有公开接口、页表格式、内存分配器、`get_pte()`、测试函数和评分脚本，不得引入本模块以外的功能。实验二、三的代码迁移属于前置准备；若尚未补齐，应说明缺失的依赖，不要在本任务中擅自实现其他模块。

**输出要求**：直接进行文件操作，使用下方 `[RELY]`、`[GUARANTEE]`、`[SPECIFICATION]` 的信息，并以工程实际代码为准。完成后简要说明改动、各分支如何满足规格以及实际构建和测试结果；未能验证的项目应说明原因，不得声称未经运行的测试已通过。

## [RELY]

只依赖本模块相关的已有接口和约定：

- `kern/mm/pmm.h` 已声明 `page_insert()`、`page_remove()`，并提供物理页地址转换、引用计数操作和页表项构造接口；`kern/mm/memlayout.h` 定义 `struct Page`、`pde_t`、`pte_t`，其中 `Page.ref` 由引用计数接口维护。
- `pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)`：返回 `la` 所在页面的末级页表项地址。`create` 为真时可分配缺失的中间级页表页，失败返回 `NULL`；为假时只查找，不分配。它支持页内偏移非零的 `la`。现有实现分配失败时可能保留此前已建立的中间页表，不提供整个页表路径的事务回滚。
- `struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)`：已有的映射查询接口，可供核验结果。
- `struct Page *pte2page(pte_t pte)`：从有效页表项取得对应的物理页描述符；只能在已确认 `PTE_V` 有效时调用。
- `ppn_t page2ppn(struct Page *page)`、`pte_t pte_create(uintptr_t ppn, int type)`：将物理页号及权限构造成页表项。`pte_create()` 自带 `PTE_V`，不会自动添加读、写或执行权限。
- `int page_ref(struct Page *page)`、`int page_ref_inc(struct Page *page)`、`int page_ref_dec(struct Page *page)`：读取、增加、减少引用计数；增减接口返回更新后的计数。不得直接把已有引用计数重置为固定值。
- `free_page(page)`：将不再被引用的物理页交还现有物理内存分配器。本模块不负责分配待映射的数据页；`page_insert()` 的 `page` 参数由调用者提供。
- `void tlb_invalidate(pde_t *pgdir, uintptr_t la)`：已有的 TLB 失效接口，当前实现使用针对地址的 `sfence.vma`。`flush_tlb()` 可刷新整个 TLB。
- 页表有效位和权限位使用工程已有的 `PTE_V`、`PTE_U`、`PTE_R`、`PTE_W`、`PTE_X` 等宏，页大小使用 `PGSIZE`；分配失败错误码为 `-E_NO_MEM`，定义于 `libs/error.h`。
- `pmm.c` 已有 `check_pgdir()`、`check_boot_pgdir()`；`tools/test_lab4.c` 中的 `test_lab4_pmm_basic()` 检查本模块。现有测试包含 `perm == 0`、`perm == PTE_W` 等调用，应保留调用者传入权限的工程语义，不擅自增加权限位或拒绝这些调用。

## [GUARANTEE]

必须在 `kern/mm/pmm.c` 中实现以下公开接口，签名与 `pmm.h` 保持一致：

```c
int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm);
void page_remove(pde_t *pgdir, uintptr_t la);
```

允许在同一标记处增加仅供本模块复用的 `static` 辅助函数，例如按已定位的页表项撤销映射；不得增加公开接口或新的全局状态。

## [SPECIFICATION]

### page_insert

**Pre-Condition**：`pgdir` 指向有效、可访问且符合现有多级页表结构的页表；物理内存管理器已经初始化；`page` 是可映射、未被分配器作为空闲页管理的有效物理页描述符，引用计数正确。`la` 是该页表支持的线性地址，可以含页内偏移；`perm` 使用工程已有权限位。本模块沿用调用方提供的页表访问同步条件。

**Post-Condition**：成功时返回 `0`，`la` 所在虚拟页映射到 `page`，页表项物理页号正确、设置 `PTE_V`，权限更新为调用者本次要求的状态。映射变化对应的引用计数调整正确，旧权限不会残留，相关 TLB 翻译在返回前失效；其他数据页映射不受影响。若不能取得所需末级页表项，返回 `-E_NO_MEM`，不得安装目标数据页映射、改变数据页引用计数或删除原有数据页映射。

**Case 1**：目标地址没有有效映射且能够取得或创建末级页表项时，建立新映射，`page` 的引用计数在原值基础上增加 `1`；不得因建立映射而清零物理页内容。

**Case 2**：目标地址已经映射到同一物理页时，更新该映射的权限，调用前后该页引用计数不变。即使原计数为 `1`，也不能在更新过程中把该页错误释放给分配器。

**Case 3**：目标地址已经映射到其他物理页时，撤销旧映射对旧物理页的一次引用；旧物理页引用计数降为 `0` 时释放，否则保留。新物理页引用计数增加 `1`，目标地址最终只映射到新物理页。

**Case 4**：所需中间级页表页因内存不足无法建立、导致末级页表项获取失败时，返回 `-E_NO_MEM`。目标数据页引用计数保持原值，已有数据页映射不变；中间页表资源的失败处理沿用现有 `get_pte()` 的行为。

**Requirements**：引用计数的增减顺序必须保证同页重复映射不会发生误释放；页表项更新和 TLB 失效应在函数返回前完成。不得通过保留旧权限位的方式实现权限更新；不得增加对 `la` 页对齐的要求。行为按本实验已有页表及权限约定实现。

### page_remove

**Pre-Condition**：`pgdir` 指向有效、可访问且符合现有多级页表结构的页表；物理内存管理器已经初始化，已有映射及物理页引用计数正确；`la` 是该页表支持的线性地址，可以含页内偏移。调用方满足与 `page_insert()` 相同的访问同步条件。

**Post-Condition**：函数返回后，`la` 所在虚拟页没有有效映射。若原来存在有效映射，其物理页引用计数减少 `1`，仅在降为 `0` 时释放；对应末级页表项清零，相关 TLB 翻译失效。若原来没有有效映射，则正常返回，不改变任何物理页引用计数和分配器状态。其他地址的映射保持有效。

**Case 1**：中间页表不存在、无法查到末级页表项时，安静返回，不为删除操作分配页表页。

**Case 2**：末级页表项存在但 `PTE_V` 未设置时，安静返回，不对无效页表项调用 `pte2page()`，不释放物理页。

**Case 3**：存在有效映射且被映射物理页仍有其他引用时，移除本次映射，引用计数减 `1`，保留物理页。

**Case 4**：存在有效映射且这是该物理页的最后一次引用时，移除映射并将引用计数降为 `0`，恰好释放该物理页一次。

**Requirements**：删除应幂等，重复删除相同地址不得重复减少引用或重复释放。本模块只撤销末级数据页映射，不回收中间级页表页；已有测试会独立清理这些页表页。有效映射被删除后，页表项清除及 TLB 失效必须在返回前完成。


# Lab4 功能模块二：内核线程创建



## 【Prompt 任务说明】



任务详情：本任务为 RISC\-V 64 教学操作系统 ucore Lab4 的功能模块二"内核线程创建"。请在 `kern/process/proc.c` 中完成 1 处工作（文件第 221 行 `//LAB4 function2 YOUR CODE` 标记处，位于既有函数 `init_main` 之后、第 224 行 `//LAB4 function3 YOUR CODE` 标记之前）：



\(1\) 实现内核线程创建全链路共 5 个函数：`alloc_proc`、`kernel_thread`、`copy_thread`、`do_fork`、`proc_init`，使第 0 个内核线程 idleproc（pid=0）与第 1 个内核线程 initproc（pid=1）在 `proc_init` 返回前创建完毕；

\(2\) 使上述实现通过注入式验收测试 `test_lab4_process_create()` 的全部断言（`tools/inject.py` 将该测试注入 `proc_init` 函数尾部执行）。



操作约束：仅允许在 `kern/process/proc.c` 第 221 行标记处新增实现代码（该标记注释本身可原样保留）；禁止修改 `proc.c` 中任何既有代码、宏、结构体引用与注释（第 1\~219 行全部内容，含 `get_pid`、`forkret`、`hash_proc`、`find_proc`、`setup_kstack`、`put_kstack`、`do_exit`、`init_main` 及全部全局量定义）；禁止改动工程中任何其它文件（含 `proc.h`、`sched.c`、`switch.S`、`pmm.c`、`vmm.c`、`trapentry.S`、`entry.S`、`Makefile` 与 `tools/` 下全部文件），保持原有底层工程逻辑原样。



输出验证要求：交付代码须使整个工程通过 `make grade` 满分（Total Score: 30/30；内部判据为 `riscv64-unknown-elf-gcc`（`-Wall -std=gnu99 -O2`）零错误构建 bin/ucore\.img 后，qemu 串口输出依次命中 3 组判定串）；本模块阶段判据为串口输出依次出现 `"[Test PMM] PASS"` → `"[Test Process Create] PASS"`；系统运行后应形成"`pmm_init`（\[Test PMM\] PASS）→ `vmm_init` → `proc_init`（\[Test Process Create\] PASS）→（模块三接管：`cpu_idle` → `schedule` → `proc_run` → `switch_to` → `init_main` 打印三行 → \[Test Schedule\] PASS）"的完整闭环，运行期验收判据为 `tools/test_lab4.c` 中 `test_lab4_process_create()` 断言集全部成立且 idleproc/initproc 字段逐条符合下述规格，且不破坏全局不变量：`proc_list`/`hash_list` 链表结构完整、`nr_free_pages()` 计数无泄漏（失败路径同样不得泄漏物理页与堆块）、所有写入严格限于 `[kstack, kstack+KSTACKSIZE)`（8KB）内核栈空间之内。



## 【Rely 依赖说明】



实现本功能仅依赖以下最小集合，请首先阅读并严格遵循：



1. `kern/process/proc.c` 第 61\~219 行已给出的既有代码：它定义了本任务全部正确性约束的来源——全局量 \`proc\_list\`、\`hash\_list\[HASH\_LIST\_SIZE\]\`（\`HASH\_LIST\_SIZE=1024\`）、\`idleproc\`、\`initproc\`、\`current\`、\`nr\_process\`（第 62\~78 行）；`get_pid()`（第 102\~142 行，`do_fork` 分配 pid 的唯一合法入口，会遍历 `proc_list` 查重）；`forkret()`（第 148\~152 行，`context.ra` 的唯一合法目标，经 `forkrets(current->tf)` 进入 `__trapret`）；`hash_proc()`/`find_proc()`（第 155\~178 行，`find_proc` 只查哈希表且仅接受 `0<pid<MAX_PID`）；`setup_kstack()`/`put_kstack()`（第 182\~199 行，以 `alloc_pages(KSTACKPAGE)`/`free_pages(..., KSTACKPAGE)` 分配/释放 2 页内核栈，失败返回 `-E_NO_MEM`）；既有声明 `kernel_thread_entry`、`forkrets`、`switch_to`（第 80\~82 行）；既有函数 \`init\_main\`（第 212\~219 行，initproc 的执行体，其第一个参数须逐字节为字符串 `"Hello world!!"`，`grade.sh` 以此判定串口输出）。新代码与它们的对应关系为"必须复用而非重写"，不得另行假设其行为。

2. `kern/process/proc.h` 中的结构体定义：`struct proc_struct` 共 14 个字段，顺序为 `state, pid, runs, kstack, need_resched, parent, mm, context, tf, pgdir, flags, name[PROC_NAME_LEN+1], list_link, hash_link`（`PROC_NAME_LEN=15`，故 name 为 16 字节）；`enum proc_state` 取值为 `PROC_UNINIT=0, PROC_SLEEPING, PROC_RUNNABLE, PROC_ZOMBIE`；`struct context` 共 14 个 `uintptr_t`，顺序为 `ra, sp, s0~s11`。不得另行假设字段名、顺序或宽度。

3. `kern/trap/trap.h` 中的 `struct trapframe`：`struct pushregs gpr`（字段名即寄存器名，含 `gpr.a0`、`gpr.s0`、`gpr.s1` 等）后接 `status, epc, badvaddr, cause` 共 4 个 `uintptr_t`。`kern/mm/memlayout.h`：`KSTACKPAGE=2`、`KSTACKSIZE=(KSTACKPAGE*PGSIZE)=8192`。`libs/error.h`：`E_NO_MEM=4`。`kern/mm/pmm.h`：`CLONE_VM=0x00000100`；`extern uintptr_t boot_pgdir_pa` 与 `extern pde_t *boot_pgdir_va`；`extern char bootstack[], bootstacktop[]`。

4. `libs/riscv.h` 中的常量与宏（精确数值）：`SSTATUS_SIE=0x00000002`、`SSTATUS_SPIE=0x00000020`、`SSTATUS_SPP=0x00000100`；`read_csr(reg)` 读、`write_csr(reg,val)` 写。特殊用法约束：`proc->pgdir` 的数值口径为"根页表的物理地址"——证据是 `kern/mm/pmm.c:149` 以 `write_csr(satp, 0x8000000000000000 | (boot_pgdir_pa >> RISCV_PGSHIFT))` 装配 satp，故必须存 `boot_pgdir_pa`，不得存虚拟地址 `boot_pgdir_va`。

5. 体系结构规则 / 语言调用约定：RISC\-V 第一个整型参数经 `a0` 传递、返回值经 `a0` 返回；`sp` 为栈指针；`s0`\~`s11` 为被调用者保存寄存器；`sret` 的返回特权级由 `sstatus.SPP` 决定、返回后的中断使能由 `sstatus.SPIE` 决定（这是 `tf.status` 各位取值的机制依据）。`kern/process/entry.S` 的 `kernel_thread_entry` 约定：以 `s1` 为参数、`jalr s0` 调用目标函数，返回后 `jal do_exit`。`kern/trap/trapentry.S` 的 `forkrets` 约定：入参 `a0=tf`，置 `sp=a0` 后转 `__trapret`，由 `RESTORE_ALL` 以 `sp` 为基址恢复全部通用寄存器与 `sstatus/sepc`，最后 `sret` 跳转至帧内 `epc`；`RESTORE_ALL` 不恢复 `x0`（硬连线零）。

6. 关键函数原型（已在 `proc.h` 声明，不得变更）：`void proc_init(void)`；`int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)`；`int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)`；`void cpu_idle(void) __attribute__((noreturn))`（属模块三，本任务不得调用、不得实现）。

7. 验收判据的来源（只读）：`tools/inject.py` 将 `tools/test_lab4.c` 的 `test_lab4_process_create()` 注入 `proc_init` 函数尾部执行；`tools/grade.sh` 以串口输出 `[Test Process Create] PASS` 为其 10 分判据。该断言集是本任务后置条件的直接来源，动手前必读。

    

## 【Guarantee 接口清单】



必须交付（全部位于 `kern/process/proc.c` 第 221 行标记处、`init_main` 之后）：



1. `static struct proc_struct *alloc_proc(void)`：分配 `sizeof(struct proc_struct)` 并完成全字段初始化，供 `do_fork` 与 `proc_init` 调用。

2. `int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)`：构造"空模板"中断帧并委托 `do_fork` 创建内核线程，供 `proc_init` 与注入测试 `test_lab4_schedule()` 调用（原型已在 `proc.h:67`）。

3. `static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)`：在新进程内核栈顶构造中断帧并设置 `context`，供 `do_fork` 调用。

4. `int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)`：创建线程主函数，完成"分配 PCB → 分配内核栈 → 设置中断帧与上下文 → 挂链 → 置就绪 → 返回 pid"七步（原型已在 `proc.h:74`）。

5. `void proc_init(void)`：初始化进程链表/哈希表，创建 idleproc 与 initproc，置 `current=idleproc`（原型已在 `proc.h:65`）。

    

允许：自行定义仅在本文件内部使用的 `static` 辅助函数（如 `copy_mm` 的空操作封装）；不允许：新增任何对外可见的非 `static` 符号；修改任何已列出的既有接口、头文件与全局量定义；在交付代码中调用 `schedule()`/`cpu_idle()`/`proc_run()`/`switch_to()`（均属模块三接口）；为 idleproc/initproc 或任何特定线程内嵌特判逻辑。



## 【Specification 行为规格】



一、`alloc_proc`



前置状态：内存管理子系统已初始化（`pmm_init` 及其中的 `kmalloc_init` 已执行），`kmalloc` 可用；中断状态不限。

后置效果（全部须成立）：



1. 返回 `kmalloc(sizeof(struct proc_struct))` 的结果；分配失败时返回 `NULL`，不得 panic。

2. 返回非 NULL 时 14 个字段逐条取值为：`state=PROC_UNINIT(0)`、`pid=-1`、`runs=0`、`kstack=0`、`need_resched=0`、`parent=NULL`、`mm=NULL`、`context` 的 14 个寄存器槽全部为 0、`tf=NULL`、`pgdir=boot_pgdir_pa`、`flags=0`、`name` 的 16 字节全部为 0。

3. 不得将返回的 PCB 挂入 `proc_list` 或 `hash_list` 的任何桶；`list_link`/`hash_link` 视为由后续 `list_add` 赋值，本函数无需初始化也不得提前挂链。

4. `x0` 为硬连线零寄存器，不涉及、也不得写回；`proc->context.ra` 必须为 0（`test_lab4_process_create` 断言 idleproc 的 `context.ra==0`）。

    

顺序约束：无（单函数内无对外可见时序）。

场景与边界：被 `do_fork` 与 `proc_init` 调用，与调用者身份无关，不得内嵌任何特判。



二、`kernel_thread`



前置状态：可正常执行 C 代码、当前栈可用；`sstatus` 寄存器当前值经 `read_csr` 可读。

后置效果（全部须成立）：



1. 在栈上构造局部 `struct trapframe tf`：先整体清零，再逐条设置 `tf.gpr.s0=(uintptr_t)fn`、`tf.gpr.s1=(uintptr_t)arg`、`tf.epc=(uintptr_t)kernel_thread_entry`、`tf.status=(read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE`。

2. 以 `do_fork(clone_flags, 0, &tf)` 创建线程（允许自行改写为 `do_fork(clone_flags | CLONE_VM, 0, &tf)`，二者在本实验中因 copy\_mm 为空操作而等价），并将其返回值原样返回；创建失败时不得吞掉或改写错误码。

3. `tf` 为栈上短命对象：本函数返回后即失效，不得将 `&tf` 存入任何全局变量或堆上位置。

    

顺序约束：无。

场景与边界：注入测试 `test_lab4_schedule()` 以 `clone_flags=0`、不同 `arg` 反复调用本函数；不得对 `fn`/`arg` 的内容做任何解释或特判。



三、`copy_thread`



前置状态：`proc` 已由 `alloc_proc` 与 `setup_kstack` 初始化完毕，`proc->kstack` 为 2 页内核栈虚拟首地址；`tf` 指向调用者构造好的模板中断帧。

后置效果（全部须成立）：



1. `proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1`（栈顶向下预留一整帧）。

2. `*(proc->tf)` 逐字节等于 `*tf`，唯一允许的差别是 `proc->tf->gpr.a0=0`（子进程返回值约定）。

3. `proc->context.ra=(uintptr_t)forkret`；`proc->context.sp=(uintptr_t)proc->tf`。

4. 不得修改 `proc->kstack` 本身；不得越出 `[proc->kstack, proc->kstack+KSTACKSIZE)` 范围写任何字节。

    

顺序约束（违反任一即视为错误）：

a\. 步骤 1 对 `proc->tf` 的赋值必须先于步骤 3 对 `context.sp` 的赋值，`sp` 必须等于最终定稿的 `tf` 地址。原理：模块三的 `switch_to` 从 `context` 恢复 `ra/sp` 后即执行 `forkret`，随后 `RESTORE_ALL` 以 `sp` 为基址恢复 `s0/s1` 并 `sret` 至帧内 `epc`；若 `context.sp` 与 `proc->tf` 不一致或帧内容未定稿，`jalr s0` 将跳转到未初始化的地址而崩溃。

b\. 步骤 2 的帧拷贝必须在 `do_fork` 返回前完成（机制原因见四\.b）。

c\. 除上述两条外不对指令序列做其它预设，实现方式由你自行决定，但必须满足全部前置/后置条件。



场景与边界：对所有经 `kernel_thread` 创建的内核线程一致执行，不得内嵌任何针对 initproc 或测试线程的判断；idleproc 不经过本函数。



四、`do_fork`



前置状态：`current` 为合法 PCB（`proc_init` 阶段即 `idleproc`）；`tf` 非 NULL（本实验中仅来自 `kernel_thread` 的栈上模板）；`nr_process < MAX_PROCESS`。

后置效果（全部须成立）：



1. 成功路径返回 `get_pid()` 分配的新 pid（首个内核线程必为 1），且 `proc->pid` 与返回值相等。

2. `proc->parent==current`；`proc->state==PROC_RUNNABLE`；`proc->runs==0`；`proc->flags==0`；`proc->mm==NULL`（本实验不做任何 mm 复制/共享，clone\_flags 不影响该结论）；`proc->pgdir==boot_pgdir_pa`。

3. `proc->kstack` 为 `setup_kstack` 分配的 2 页栈首地址（非 0）。

4. 三的断言 1\~4 全部成立。

5. `proc` 被挂入 `proc_list`（经 `list_add`）与 `hash_list[pid_hashfn(proc->pid)]`（经 `hash_proc`）；`nr_process` 恰好加 1。

6. 失败路径：若 `alloc_proc` 返回 NULL，返回 `-E_NO_MEM`；若 `setup_kstack` 失败，已分配的 PCB 须 `kfree` 后返回 `-E_NO_MEM`。两种失败均不得泄漏任何物理页与堆块，不得将 `proc` 挂入任何链表，不得改动 `nr_process`。

    

顺序约束（违反任一即视为错误）：

a\. 一切可能失败的步骤（`alloc_proc` 内的 `kmalloc`、`setup_kstack` 内的 `alloc_pages`）必须先于"挂链与 `nr_process` 加一"完成。原理：`get_pid()` 遍历 `proc_list` 并读取每个节点的 `pid` 字段做查重，半初始化节点会使查重无意义并可能产生重复 pid；且失败路径一旦挂链就必须再从两条链表摘除，任何遗漏即留下野节点，后续遍历崩溃。

b\. `*tf` 到 `proc->tf` 的拷贝必须在本函数返回前完成，返回后不得保存或再次解引用 `tf` 指针。原理：`tf` 是 `kernel_thread` 栈上的局部对象，返回后其存储随时被后续调用覆盖；线程首次运行时 `RESTORE_ALL` 只从 `proc->tf` 恢复寄存器，读到被覆盖的垃圾即崩溃。

c\. `hash_proc(proc)` 必须先于本函数返回。原理：`proc_init` 在 `kernel_thread` 返回后立即以 `find_proc(pid)` 定位 initproc，而 `find_proc` 只查哈希表。

d\. 除上述三条外不对指令序列做其它预设，实现方式由你自行决定，但必须满足全部前置/后置条件。



场景与边界：本实验中仅被 `kernel_thread` 调用；`stack` 参数不使用（不得用它覆盖 `proc->kstack`）；不得开中断、不得触发调度；与 clone\_flags 的具体取值无关，不得内嵌任何针对标志位的特判分支（除允许的空操作透传外）。



五、`proc_init`



前置状态：`vmm_init()` 已执行完毕；中断仍为关闭状态；`proc_list`、`hash_list`、`nr_process` 处于 \.bss 零初值。

后置效果（全部须成立，与 `test_lab4_process_create()` 断言一一对应）：



1. `list_init(&proc_list)`；对 `i∈[0,1024)` 逐桶执行 `list_init(&hash_list[i])`。

2. `idleproc=alloc_proc()`，失败则 panic；逐条设置：`pid=0`、`state=PROC_RUNNABLE`、`kstack=(uintptr_t)bootstack`、`need_resched=1`、名称为 `"idle"`；`nr_process` 加 1；将其挂入 `proc_list` 与 `hash_list[pid_hashfn(0)]`。其余字段保持 `alloc_proc` 定稿值：`parent==NULL`、`mm==NULL`、`tf==NULL`、`runs==0`、`flags==0`、`context.ra==0`。

3. 经 `kernel_thread(init_main, "Hello world!!", 0)` 创建 initproc，返回值 `<=0` 则 panic；随后 `initproc=find_proc(该 pid)` 且结果非 NULL，名称置为 `"init"`。

4. `current=idleproc`；函数返回时 `current==idleproc`、`idleproc!=NULL`、`initproc!=NULL`、`nr_process==2`。

5. initproc 的 `tf->gpr.s1` 所指向的字符串逐字节为 `"Hello world!!"`（来源：`grade.sh` 要求串口输出 `To U: "Hello world!!".`，而 `init_main` 直接打印该参数）。

6. 不得修改 `idleproc->context` 的任何槽位；不得调用 `schedule()`/`cpu_idle()`/`proc_run()`/`switch_to()`；不得改变全局中断使能状态。

    

顺序约束（违反任一即视为错误）：

a\. 效果 1 的链表初始化必须先于效果 3 首次调用 `kernel_thread`（其内部的 `get_pid` 遍历 `proc_list`）。原理：未经 `list_init` 的链表头其 `next` 指针为 0，首次 `list_next` 即空指针解引用，内核立即崩溃。

b\. `current=idleproc` 的赋值不得晚于本函数返回——注入测试在函数尾断言 `current==idleproc`。

c\. 除上述两条外不对指令序列做其它预设，实现方式由你自行决定，但必须满足全部前置/后置条件。



场景与边界：本函数仅在 `kern_init` 中执行一次；与中断是否开启、时钟是否运行无关，不得内嵌任何针对启动阶段的特判逻辑（本规格已列明的行为除外）。



# Lab4 功能模块三：进程调度提示词

本文件依据当前源码与课程四段式规范整理最终提示词，便于复现与检查。基线是 `lab4` 分支提交 `a9b595ba404d5fda701e95d0f378516ddd334791`。模块三的学号标记沿用该分支已有的 `2411645`。所有源码路径均相对于 `lab4/code/`。

本提示词只覆盖模块三。模块二必须提供有效的首次执行现场；基线中 `copy_thread()` 的栈指针遗漏由单独的 [依赖修复补充提示词](module2_stack_prompt.md) 处理，当前源码已完成该修复。

## [PROMPT]

任务：完成 Lab4 功能模块三“进程调度”，使已创建的内核线程能够交接 CPU，并保存、恢复各自的执行现场。在 `kern/process/proc.c` 实现 `cpu_idle()`、`proc_run()`，在 `kern/schedule/sched.c` 实现 `schedule()`，在 `kern/process/switch.S` 实现 `switch_to()`。

操作要求：必须在项目中修改实际文件。先阅读目标文件及 `kern/process/proc.h`、`kern/process/entry.S`、`kern/trap/trapentry.S`、`kern/mm/pmm.h`、`kern/mm/pmm.c`、`kern/sync/sync.h` 和 `libs/riscv.h`。仅在上述三个目标文件的 `LAB4 function3` 标记处补全模块三，保留注释并将 `YOUR CODE` 替换为学号。保留其他模块、结构体布局和接口。测试注入和额外测试代码放在临时副本中，不修改仓库评分用例或伪造 PASS。使用兼容环境编译并运行原仓库 `make grade`，报告实际结果。

输出要求：依据下面的可信上下文、接口清单和行为规格完成代码，并以工程中的真实定义为准。提供 Markdown 说明、可复现的验证命令或脚本及真实日志；说明编译、评分和边界验证结果。

## [RELY]

- `struct context` 的字段顺序为 `ra, sp, s0, s1, ..., s11`，每项均为 RV64 的 `uintptr_t`。
- `struct proc_struct` 提供 `state`、`runs`、`pgdir`、`context` 和 `list_link`；`need_resched` 的类型是 `volatile bool`。
- `proc_list` 是循环双向链表；`current` 是当前线程，`idleproc` 是空闲线程。当前分支的模块二把 idle 也挂入了 `proc_list`。
- 可运行状态是 `PROC_RUNNABLE`，同时涵盖就绪和正在运行，后者由 `current` 区分；`PROC_UNINIT`、`PROC_SLEEPING` 和 `PROC_ZOMBIE` 均不得选中运行。
- `local_intr_save(flag)` 记录进入时的 SIE 并关闭本地中断；`local_intr_restore(flag)` 仅在标志为真时开启中断。标志为假时它不会主动关闭中断，因此临界区内必须一直保持关闭，嵌套调用不得提前开启。
- `proc->pgdir` 非零时保存页表根的物理地址，零值在本模块约定为使用 `boot_pgdir_pa`。有效根地址按页对齐。RV64 Sv39 的 satp 为 `((uintptr_t)SATP_MODE_SV39 << 60) | (pgdir >> RISCV_PGSHIFT)`。`lsatp()` 的参数和模式位是 Sv32 遗留，不适用于本模块。
- `flush_tlb()` 执行 `sfence.vma`。更改页表基址后必须刷新 TLB，以免相同虚拟地址继续使用旧映射。
- `LOAD`、`STORE`、`REGBYTES` 来自 `riscv.h`，在 RV64 下展开为 `ld`、`sd` 和 8。
- 模块二已经安排 `context.ra = forkret`、`context.sp = tf`。首次执行链为 `switch_to -> forkret -> forkrets -> __trapret -> sret -> kernel_thread_entry`，后续进入线程函数。
- 本规格针对单核内核线程的协作调度；共享的内核代码、数据和切换期间需要访问的栈、PCB 在相关页表中保持可访问。

## [GUARANTEE]

```c
void cpu_idle(void); // proc.h 已声明 noreturn
void schedule(void);
void proc_run(struct proc_struct *proc);
void switch_to(struct context *from, struct context *to);
```

`cpu_idle` 和 `proc_run` 位于 `kern/process/proc.c`，`schedule` 位于 `kern/schedule/sched.c`，`switch_to` 位于 `kern/process/switch.S`。不改变结构体布局、接口签名和既有调用约定。

可以按需添加本模块内部的 `static` 辅助函数；不得新增公开接口。模块二依赖修复的接口清单见补充提示词。

## [SPECIFICATION]

### cpu_idle

**Pre-Condition**：进程管理已初始化，`current == idleproc`，`idleproc` 和进程链表有效。

**Post-Condition**：函数不正常返回，持续维持空闲线程的调度循环；每次获得 CPU 且检测到调度请求时执行调度，从调度调用返回后继续检查。

**Case 1**：没有调度请求时继续等待，不触发上下文切换。

**Case 2**：存在调度请求时调用 `schedule()`。若其他线程接管 CPU，空闲循环暂时挂起；idle 再次获得 CPU 后继续循环。

**Requirements**：由调度器选择目标，空闲循环自身不切换页表或直接调用 `switch_to()`；不扩展时间片抢占或多核调度。

### schedule

**Pre-Condition**：`current`、`idleproc` 和循环双向链表 `proc_list` 有效。所有普通线程均已正确入链，包括当前线程为普通线程时的节点；idle 可以入链或单独存在，并始终可作为可运行的后备线程。进入时中断可以开启或关闭。

**Post-Condition**：本次选择前清除调用线程的 `need_resched`，选择一个合法可运行线程，且本次选择仅使该线程的 `runs` 增加 1。目标与调用线程不同时交接 CPU；目标相同时继续执行，不切换上下文。调用线程以后从本次调用返回时，恢复其进入本次调用前的中断状态。

**Case 1**：存在其他普通可运行线程时，从当前普通线程的后继节点开始循环查找；当前为 idle 时从链表头开始。选择遍历顺序中的第一个普通 `PROC_RUNNABLE` 线程，跳过头节点、idle 和不可运行线程。

**Case 2**：当前普通线程是唯一可运行的普通线程时，必须选择当前线程，其 `runs` 因本次选择增加 1，不调用 `proc_run()`，不切换上下文或页表。

**Case 3**：没有普通可运行线程时选择 idle，其 `runs` 因本次选择增加 1。当前已经是 idle 时直接继续；否则切换到 idle。

**Requirements**：清除请求、扫描链表、更新计数和发起切换都处于本地中断保护范围。查找在有限遍历内结束，正确处理空链表、仅 idle、全部普通线程不可运行、idle 未入链及链表回绕。计数约束针对本次选择；调用线程挂起期间其他调度调用可以继续更新计数。

### proc_run

**Pre-Condition**：`current` 和目标 PCB 有效。目标不等于当前线程时，目标是可运行线程，其上下文、栈和恢复入口有效；目标 `pgdir` 非零时指向有效且按页对齐的 Sv39 根页表物理地址，为零时使用有效的 `boot_pgdir_pa`。相关页表具有切换所需的内核映射。进入时中断可以开启或关闭。

**Post-Condition**：切换到另一线程时，在交出控制权前使 `current` 和有效地址空间对应目标线程，并保存旧线程的续执行现场，使目标从保存位置或首次入口继续。旧线程以后从本次调用返回时，`current` 再次指向旧线程，且其进入本函数前的中断状态已恢复。

**Case 1**：目标等于当前线程时直接返回，保持 `current`、satp、上下文和中断状态不变。

**Case 2**：目标不同且页表根非零时，在同一中断保护范围内更新当前线程、启用目标的 Sv39 地址空间、使旧 TLB 翻译失效并切换上下文。

**Case 3**：目标不同且页表根为零时，按照 Case 2 切换，但采用启动页表。

**Requirements**：更新 `current`、satp、刷新 TLB、切换上下文的顺序必须保证目标不会在旧地址空间中执行。旧线程被重新调度后从自身的切换调用之后继续，再恢复自身的中断状态；不能提前把旧线程的中断标志应用到新线程。不在此函数修改 `runs` 或决定调度策略。

### switch_to

**Pre-Condition**：依 RISC-V 调用约定，a0 为 `from`、a1 为 `to`，两者指向有效且互不重叠的 `struct context`；`from` 可写，`to` 包含可恢复的栈和续执行地址。调用者已完成页表切换并保持本地中断关闭。

**Post-Condition**：旧线程的 ra、sp、s0–s11 已按结构体布局保存到 `from`，目标对应寄存器已从 `to` 恢复，执行流转到目标的续执行位置。旧线程以后被恢复时，可从原切换调用之后继续；首次执行的线程进入预置入口。

**Requirements**：使用 RV64 寄存器宽度，偏移与 `struct context` 一致，共保存、恢复 14 个寄存器。先完成旧现场保存，再恢复目标现场；读取目标上下文期间保留可用的目标地址。函数只切换现场，不选择线程、不修改 PCB 状态或 satp、不自行恢复中断。a0–a7、t0–t6 属于调用者保存寄存器；Trap 的完整现场由已有 Trap frame 机制负责。

### 验收要求

在兼容工具链环境中完成 clean 构建及原仓库 `make grade`，记录实际退出码、各项结果和总分。额外边界验证应覆盖链表回绕、idle 入链或未入链、唯一可运行线程、相同目标不切换、页表回退、不同地址空间、中断状态恢复和寄存器往返恢复。

复现命令见 [manual_demo.md](manual_demo.md)。`initproc` 打印完成后进入既有 `do_exit()` 的 `process exit!!` 占位逻辑属于当前 Lab4 的预期终点，不要求在模块三补写进程退出与资源回收。
