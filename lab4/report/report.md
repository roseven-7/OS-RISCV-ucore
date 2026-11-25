# Lab4 实验报告：进程管理

## 一、实验目的与内容

Lab4 在物理内存管理、页表和 Trap 机制的基础上，进一步实现内核线程的创建、登记、调度和上下文切换。实验沿三项功能展开：虚拟内存页操作维护页表映射，进程创建初始化建立 idleproc 和 initproc，进程调度则让已建立的内核线程交接 CPU。

本报告按实验指导书的章节组织，记录三个功能模块的实现、提示词设计和验证结果，以及相关思考题。

## 二、对本章节整体逻辑线的理解

本章按“准备虚拟内存 → 建立线程对象 → 运行线程”的顺序逐步推进。前一阶段为后一阶段提供必要条件：页表和物理页操作使内核可以准备地址空间，PCB 和内核栈让内核能够保存线程状态，调度器再把这些状态交给 CPU 执行。

首先，功能模块一在现有 Sv39 多级页表框架上实现 `page_insert()` 和 `page_remove()`。建立映射时，页表项、物理页引用计数和 TLB 必须保持一致；删除映射时也要正确减少引用并使旧翻译失效。这个模块为后续虚拟内存操作提供基本的映射维护能力。

其次，功能模块二初始化进程管理结构和 idleproc，创建 initproc，并为新线程分配 PCB、内核栈、PID 和初始 Trap frame。`kernel_thread()` 把函数入口与参数组织为首次运行所需的状态，`do_fork()` 把这些状态与线程资源登记到进程表和链表中。新线程经 `forkret`、`forkrets` 和 `__trapret` 恢复现场后，进入 `kernel_thread_entry` 执行线程函数。

最后，功能模块三使线程真正轮流使用 CPU。idle 在 `cpu_idle()` 中检查调度请求；`schedule()` 沿循环进程链表选择 runnable 线程；`proc_run()` 在保护区域更新 `current` 和 Sv39 地址空间；`switch_to()` 保存旧线程并恢复目标线程的寄存器上下文。地址空间改变后刷新 TLB，避免同一虚拟地址沿用旧映射。

整体执行流可以概括为：

```text
kern_entry 启用启动页表，建立内核虚拟地址执行环境
  → kern_init 清零 BSS、读取设备树并初始化控制台
  → pmm_init 管理物理页面并检查启动页表
  → pic_init / idt_init 设置中断处理基础
  → vmm_init 检查虚拟内存框架
  → proc_init 初始化 idleproc 并创建 initproc
  → clock_init 准备时钟中断，intr_enable 开启中断
  → cpu_idle 检查调度请求
  → schedule 选择线程
  → proc_run 更新 current 和 satp，刷新 TLB
  → switch_to 切换执行现场
  → 新线程首次恢复 Trap frame 并执行线程函数
```

本模块的 `schedule()` 是协作调度：测试线程主动请求并调用调度器。时钟中断提供了事件来源，但本实验没有实现时间片抢占策略。init 函数返回后进入已有的 `do_exit()` panic 占位逻辑；进程退出和资源回收不属于本次模块三实现范围。

## 三、项目组成与初始化执行流

### 3.1 主要文件及职责

| 文件 | 作用 |
| --- | --- |
| `code/kern/init/entry.S` | 建立启动期 Sv39 页表、切换到内核虚拟地址并进入 `kern_init()`。 |
| `code/kern/init/init.c` | 组织物理内存、虚拟内存、进程和时钟等初始化，最后进入 `cpu_idle()`。 |
| `code/kern/mm/pmm.c` | 管理物理页面，实现页表映射维护、TLB 失效和启动页表检查。 |
| `code/kern/mm/vmm.c` | 提供虚拟内存区域管理框架；当前 Lab4 尚未启用完整缺页处理。 |
| `code/kern/process/proc.h` | 定义进程状态、`struct context` 和 `struct proc_struct`。 |
| `code/kern/process/proc.c` | 管理 PCB、内核线程创建、初始 Trap frame、idle 循环和进程切换。 |
| `code/kern/process/entry.S` | 定义内核线程的首次入口 `kernel_thread_entry`。 |
| `code/kern/process/switch.S` | 实现 `switch_to()` 的寄存器现场保存与恢复。 |
| `code/kern/schedule/sched.c` | 实现 runnable 线程选择和 idle 回退。 |
| `code/kern/trap/trapentry.S` | 定义通用 Trap frame 的保存与恢复路径。 |
| `code/kern/sync/sync.h` | 保存 SIE 状态、关闭本地中断并按原状态恢复。 |
| `code/libs/riscv.h` | 提供 CSR、Sv39 常量及汇编访存宏。 |

### 3.2 初始化与首次运行

`kern_entry` 先启用启动页表，再跳转到高地址映射中的 `kern_init()`。内核完成设备树、控制台、物理内存和虚拟内存初始化后调用 `proc_init()`：它登记作为空闲线程的 idleproc，并调用 `kernel_thread()` 创建 initproc。随后初始化时钟并开启中断，进入 idle 循环。

首次切换到 initproc 时，`context.ra` 指向 `forkret`、`context.sp` 指向 Trap frame。`forkret` 进入 `forkrets` 和 `__trapret`，Trap 返回路径恢复通用寄存器后由 `sret` 进入 `kernel_thread_entry`。因此，首次运行需要同时正确准备切换上下文和 Trap frame；只设置 `context.sp` 并不能代替 Trap frame 中的 `gpr.sp`。

## 四、功能模块与练习

### 功能模块一：虚拟内存页操作

#### 1. 功能理解与实现

模块一在 `code/kern/mm/pmm.c` 中实现 `page_insert()` 和 `page_remove()`，维护虚拟地址到物理页的映射。页表项、物理页的引用计数与 TLB 中缓存的地址翻译必须保持一致。

`page_insert()` 先调用 `get_pte(pgdir, la, 1)` 获取末级页表项，必要时创建中间页表；获取失败返回 `-E_NO_MEM`。成功后先增加新物理页的引用计数，再根据原页表项处理：

- 原来没有有效映射时，直接写入新映射。
- 原来映射的就是同一物理页时，抵消刚才增加的引用计数，避免重复插入导致计数增长；仍重新写入页表项，因此可以更新权限。
- 原来映射的是另一物理页时，调用 `page_remove()` 删除旧映射，再写入新映射。

最后通过 `pte_create(page2ppn(page), perm)` 写入页表项，并调用 `tlb_invalidate()`，使后续地址翻译看到更新后的映射。

`page_remove()` 使用 `get_pte(pgdir, la, 0)` 查找，缺少中间页表时不会分配。只有页表项存在且有效时才减少对应物理页的引用计数；计数降为零时释放物理页，然后清空页表项并使该地址的 TLB 翻译失效。没有有效映射时直接返回，因此重复删除不会重复释放。

`get_pte()` 创建中间页表时逐级分配并清零，若后一级分配失败，之前已创建的上级页表可能保留；本实现不保证对中间页表分配进行完整回滚。

#### 2. Spec 与 Prompt 的设计

提示词按 `[PROMPT]`、`[RELY]`、`[GUARANTEE]`、`[SPECIFICATION]` 四部分组织：`[PROMPT]` 指定目标文件和最小修改范围；`[RELY]` 核对页表项、引用计数、物理页分配及 TLB 接口；`[GUARANTEE]` 保持两个函数的签名与返回约定；`[SPECIFICATION]` 分别写明映射不存在、重复映射同一页、替换其他页、删除无效映射和页表分配失败等分支。这样可以把引用计数和失效 TLB 的时机明确到具体操作。完整提示词见同目录的 `prompts.md`。

#### 3. 验证结果

根据用户提供的既往运行日志，QEMU 输出 `check_alloc_page() succeeded!`、`check_pgdir() succeeded!` 和 `check_boot_pgdir() succeeded!`；`make grade` 的 `check PMM` 为 OK，三项总分为 30/30。评分中的 PMM 检查覆盖初次映射、替换、同页重复插入、删除和重复删除；这些结果不能证明页表分配失败等所有边界情况都已覆盖。本次补写报告未重新运行测试。

### 功能模块二：进程创建与初始化  

#### 1. 功能理解与关键约束

模块二把系统从"已经能运行内核代码"推进到"已经能创建并登记多个内核线程"。它包含六个相互配合的函数，分工如下：

- `alloc_proc()`：分配一个 `struct proc_struct` 并把所有字段置于安全的初始状态，得到一个"干净"的 PCB；
- `proc_init()`：初始化进程管理全局结构，把当前执行现场直接包装成 idleproc，并创建第一个真正的内核线程 initproc；
- `kernel_thread()`：把普通内核函数的入口 `fn` 和参数 `arg` 整理成线程首次运行所需的临时 Trap frame，再交给 `do_fork()`；
- `do_fork()`：把 PCB、内核栈、PID、链表、状态位等资源真正组合成一个可运行实体，返回新线程 PID 或负错误码；
- `copy_thread()`：把 Trap frame 安放到新线程自己的内核栈顶，并设置首次运行所需的 `context`；
- `copy_mm()`：地址空间处理接口，本实验阶段内核线程共享内核地址空间，仅保留函数形态作为占位。

这个模块最容易出错的地方是"线程生命周期状态"与"资源挂接顺序"不一致，关键约束有四点：

1. **PCB 必须是安全空白状态**。`alloc_proc()` 若遗漏字段初始化，后续代码可能误用未定义值（例如未清零的 `context` 或未置空的 `tf`）。
2. **idleproc 不是普通 fork 出来的线程**。它直接复用当前执行现场：PID 固定为 0，内核栈就是 `bootstack`，`need_resched` 初始置 1 以触发首次调度，`current` 必须指向它。
3. **首次运行链路必须完整**。`kernel_thread()` 与 `copy_thread()` 必须与 `forkret`、`forkrets`、`__trapret`、`kernel_thread_entry` 配合成正确的恢复链；只设置 `context.sp` 不能代替 Trap frame 中 `gpr.sp` 的有效性。
4. **`do_fork()` 的顺序与失败清理**。PID 分配、哈希表与进程链表挂接、`nr_process` 计数和状态位设置必须按正确顺序进行，失败路径要按申请的反序释放资源，否则会出现资源泄漏或僵尸 PCB。

模块完成后，系统中至少存在 idleproc（PID 0）和 initproc（PID 1）两个线程，且 initproc 必须能在模块三的调度中被真正切换执行。

#### 2. 对实现代码的理解

`alloc_proc()` 用 `kmalloc()` 分配 PCB 后逐字段初始化：状态置为 `PROC_UNINIT`（尚未进入调度视野），`pid` 置 -1（尚未分配），内核栈、父进程、Trap frame 指针清零，`context` 整体清零，`pgdir` 先指向启动页表，进程名清空。

```c
//LAB4 function2 2411645

static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->runs = 0;
        proc->kstack = 0;
        proc->need_resched = 0;
        proc->parent = NULL;
        proc->mm = NULL;
        memset(&(proc->context), 0, sizeof(struct context));
        proc->tf = NULL;
        proc->pgdir = boot_pgdir_pa;
        proc->flags = 0;
        memset(proc->name, 0, sizeof(proc->name));
    }
    return proc;
}
```

`kernel_thread()` 在自己的栈上构造一个临时 Trap frame：`s0` 保存线程函数入口 `fn`，`s1` 保存参数 `arg`，`epc` 指向 `kernel_thread_entry`，`status` 置位 `SSTATUS_SPP | SSTATUS_SPIE` 并清除 `SSTATUS_SIE`，保证 Trap 返回后处于 S 态、上次中断使能置位但当前中断关闭。随后以 `CLONE_VM` 标志调用 `do_fork()`。

`copy_thread()` 把临时 Trap frame 复制到新线程内核栈顶，并让 `context.ra = forkret`、`context.sp = proc->tf`：

```c
// copy_thread - setup the trapframe on the process's kernel stack top and
//               setup the kernel entry point and stack of process
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = esp ? esp : (uintptr_t)proc->tf;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}
```

由此形成新线程的首次运行链：`switch_to` 恢复 `context` 后跳到 `forkret`，`forkret` 调 `forkrets(current->tf)`，`__trapret` 的 `RESTORE_ALL` 把 Trap frame 装入全部通用寄存器并 `sret` 到 `kernel_thread_entry`；入口汇编执行 `move a0, s1; jalr s0` 调用线程函数，函数返回后落入 `jal do_exit`。因此 `context.sp` 和 Trap frame 的 `gpr.sp` 处于两个不同的恢复阶段，必须分别有效。

`copy_mm()` 本阶段直接返回 0：内核线程共享内核地址空间，不做用户地址空间复制，但保留接口形态供后续实验扩展。

`do_fork()` 按"检查上限 → 分配 PCB → 记录父进程 → 建内核栈 → 处理地址空间 → 布置首次运行现场 → 分配 PID 并入哈希表、进程链表 → 计数加一 → 置 `PROC_RUNNABLE`"的顺序执行；失败时沿 `goto` 标签按申请的反序清理（先 `put_kstack()` 再 `kfree()`），状态位置为 runnable 是最后一步，保证线程一旦被调度器看到就是完整可用的。

`proc_init()` 初始化 `proc_list` 和 `hash_list` 后，手工构造 idleproc：PID 0、`PROC_RUNNABLE`、内核栈为 `bootstack`、`need_resched = 1`，入链入哈希表并令 `current = idleproc`；随后用 `kernel_thread(init_main, "Hello world!!", 0)` 创建 initproc，通过 `find_proc()` 取回 PCB 并命名 "init"，最后用断言检查 `idleproc->pid == 0` 且 `initproc->pid == 1`。

#### 3. Spec 与 Prompt 的设计

模块二的 prompt 沿用 `[PROMPT]`、`[RELY]`、`[GUARANTEE]`、`[SPECIFICATION]` 四段式组织，设计思路如下：

- **[PROMPT] 界定范围**：明确目标文件为 `kern/process/proc.c`，目标函数为上述六个接口，只允许在 `LAB4 function2` 标记处补全，保留注释、结构体布局和既有调用约定，并以工程中的真实定义为准。
- **[RELY] 核对上下文**：从工程中确认 `struct proc_struct`、`struct context`、`struct trapframe` 的字段布局，`proc_list`、`hash_list`、`idleproc`、`initproc`、`current`、`nr_process` 等全局量，以及 `kmalloc()`、`alloc_pages()`、`get_pid()`、`hash_proc()`、`set_proc_name()`、`find_proc()` 等可用接口；同时列出首次运行链涉及的符号（`forkret`、`forkrets`、`__trapret`、`kernel_thread_entry`）和 `sstatus` 相关位（`SSTATUS_SPP`、`SSTATUS_SPIE`、`SSTATUS_SIE`）的语义。
- **[GUARANTEE] 固定接口与约定**：六个函数的签名不变；`kernel_thread()` 与 `do_fork()` 返回新线程 PID，失败返回负错误码；`alloc_proc()` 失败返回 NULL；`copy_thread()`、`copy_mm()` 作为内部辅助接口。
- **[SPECIFICATION] 写清前置/后置条件与关键分支**：`alloc_proc()` 的后置条件是 PCB 全部字段处于安全空白状态；`do_fork()` 写明进程数上限检查、资源申请与反序清理的顺序、"状态置为 runnable 必须在所有挂接完成之后"的时序要求；`proc_init()` 写明 idleproc 复用当前执行现场这一特殊性（PID 0、`bootstack`、`need_resched = 1`），以及完成后 `idleproc`/`initproc` PID 分别为 0 和 1 的不变式。

针对调试中暴露的首次运行栈指针问题，另写了一份补充提示词单独约束 `copy_thread()` 中 `gpr.sp` 的取值规则（非零 `esp` 用调用者提供的栈，零值回退到 Trap frame 地址），见 [`report/module2_stack_prompt.md`](report/module2_stack_prompt.md)。

#### 4. 验证结果与问题

**验证结果。** 与模块三同一环境下构建并运行原仓库 `make grade`，Process Create 测试为 OK，三项总分 30/30（完整日志见模块三第 5 节及 [`grade.log`](report/validation/grade.log)）。QEMU 实际运行中 initproc 正常打印 `this initproc, pid = 1, name = "init"` 及问候语，说明新线程经完整首次运行链真正执行了线程函数；init 返回后进入既有 `do_exit()` 的 `process exit!!` 占位逻辑，属于当前实验框架的预期终点。

**发现的问题：首次运行恢复了无效栈指针。** 初始实现中 Process Create 测试通过，但 init 线程未能正常执行。排查发现 `kernel_thread()` 清零的临时 Trap frame 中 `gpr.sp` 为零，`copy_thread()` 原先未为其赋值；`RESTORE_ALL` 把该零值装入 `sp` 后，新线程没有可用的内核栈。修复是在 `copy_thread()` 中补入：

```c
proc->tf->gpr.sp = esp ? esp : (uintptr_t)proc->tf;
```

非零 `esp` 使用调用者提供的初始栈，零值使用 Trap frame 自身地址（线程使用该地址下方的内核栈空间）。这个问题说明：Process Create 测试只检查 PCB 部分字段，不能保证线程真正跑得起来；验证创建功能必须结合调度后的实际执行结果。该修复单独归为模块二的依赖修复，不扩展其余功能。

### 功能模块三：进程调度

#### 1. 功能理解与关键约束

模块三包含四个相互配合的接口：`cpu_idle()` 负责空闲循环，`schedule()` 选择目标线程，`proc_run()` 更新当前线程和地址空间，`switch_to()` 保存并恢复 CPU 的被调用者保存寄存器。

`schedule()` 在本地中断保护下清除 `need_resched`，从当前线程的后继节点循环查找普通 runnable 线程。idle 即使登记在链表中，也只作为没有普通 runnable 线程时的后备。选中线程的 `runs` 增加一次；若唯一 runnable 的普通线程就是当前线程，则继续运行而不进行无意义切换。

`proc_run()` 先保存并关闭中断，再更新 `current`、写入目标 Sv39 `satp` 并刷新 TLB，随后调用 `switch_to()`。目标页表根为零时使用启动页表。旧线程以后重新获得 CPU 时，从自己的 `switch_to()` 调用之后继续，再按照保存的中断状态恢复。

`switch_to()` 按 `struct context` 的布局保存和恢复 `ra`、`sp`、`s0` 至 `s11`。函数使用 RV64 的 64 位寄存器宽度；调用者保存寄存器不由该上下文结构负责。Trap frame 则负责 Trap 进入和返回时的完整通用寄存器现场，两者解决的是不同层次的保存需求。

#### 2. Spec 与 Prompt 的设计

模块三 prompt 按课程的 `[PROMPT]`、`[RELY]`、`[GUARANTEE]`、`[SPECIFICATION]` 四段式组织。`[PROMPT]` 明确文件、目标函数和允许修改范围；`[RELY]` 从工程中核对上下文布局、进程状态、链表、中断宏和 Sv39 地址空间约定；`[GUARANTEE]` 列出必须交付的四个接口；`[SPECIFICATION]` 为各函数写出前置条件、后置条件、关键分支和时序要求。

规格中特别写明 idle 可能在链表中或单独存在、普通线程唯一可运行时必须继续选中自身、中断状态需按调用前状态恢复，以及页表根为零时使用启动页表。这样可以避免只描述“切换到一个 runnable 线程”而遗漏边界行为。完整提示词见 [`report/module3_prompt.md`](report/module3_prompt.md)；首次运行栈指针的依赖修复单列于 [`report/module2_stack_prompt.md`](report/module2_stack_prompt.md)。

完整提示词如下（四段式：Prompt / Rely / Guarantee / Specification）：

````markdown
【Prompt 任务说明】

任务：完成 Lab4 功能模块三“进程调度”，使已创建的内核线程能够交接 CPU，并保存、恢复各自的执行现场。在 `kern/process/proc.c` 实现 `cpu_idle()`、`proc_run()`，在 `kern/schedule/sched.c` 实现 `schedule()`，在 `kern/process/switch.S` 实现 `switch_to()`。

操作要求：必须在项目中修改实际文件。先阅读目标文件及 `kern/process/proc.h`、`kern/process/entry.S`、`kern/trap/trapentry.S`、`kern/mm/pmm.h`、`kern/mm/pmm.c`、`kern/sync/sync.h` 和 `libs/riscv.h`。仅在上述三个目标文件的 `LAB4 function3` 标记处补全模块三，保留注释并将 `YOUR CODE` 替换为学号。保留其他模块、结构体布局和接口。测试注入和额外测试代码放在临时副本中，不修改仓库评分用例或伪造 PASS。使用兼容环境编译并运行原仓库 `make grade`，报告实际结果。

输出要求：依据下面的可信上下文、接口清单和行为规格完成代码，并以工程中的真实定义为准。提供 Markdown 说明、可复现的验证命令或脚本及真实日志；说明编译、评分和边界验证结果。

【Rely 依赖说明】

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

【Guarantee 接口清单】

```c
void cpu_idle(void); // proc.h 已声明 noreturn
void schedule(void);
void proc_run(struct proc_struct *proc);
void switch_to(struct context *from, struct context *to);
```

`cpu_idle` 和 `proc_run` 位于 `kern/process/proc.c`，`schedule` 位于 `kern/schedule/sched.c`，`switch_to` 位于 `kern/process/switch.S`。不改变结构体布局、接口签名和既有调用约定。

可以按需添加本模块内部的 `static` 辅助函数；不得新增公开接口。模块二依赖修复的接口清单见补充提示词。

【Specification 行为规格】

## cpu_idle

**Pre-Condition**：进程管理已初始化，`current == idleproc`，`idleproc` 和进程链表有效。

**Post-Condition**：函数不正常返回，持续维持空闲线程的调度循环；每次获得 CPU 且检测到调度请求时执行调度，从调度调用返回后继续检查。

**Case 1**：没有调度请求时继续等待，不触发上下文切换。

**Case 2**：存在调度请求时调用 `schedule()`。若其他线程接管 CPU，空闲循环暂时挂起；idle 再次获得 CPU 后继续循环。

**Requirements**：由调度器选择目标，空闲循环自身不切换页表或直接调用 `switch_to()`；不扩展时间片抢占或多核调度。

## schedule

**Pre-Condition**：`current`、`idleproc` 和循环双向链表 `proc_list` 有效。所有普通线程均已正确入链，包括当前线程为普通线程时的节点；idle 可以入链或单独存在，并始终可作为可运行的后备线程。进入时中断可以开启或关闭。

**Post-Condition**：本次选择前清除调用线程的 `need_resched`，选择一个合法可运行线程，且本次选择仅使该线程的 `runs` 增加 1。目标与调用线程不同时交接 CPU；目标相同时继续执行，不切换上下文。调用线程以后从本次调用返回时，恢复其进入本次调用前的中断状态。

**Case 1**：存在其他普通可运行线程时，从当前普通线程的后继节点开始循环查找；当前为 idle 时从链表头开始。选择遍历顺序中的第一个普通 `PROC_RUNNABLE` 线程，跳过头节点、idle 和不可运行线程。

**Case 2**：当前普通线程是唯一可运行的普通线程时，必须选择当前线程，其 `runs` 因本次选择增加 1，不调用 `proc_run()`，不切换上下文或页表。

**Case 3**：没有普通可运行线程时选择 idle，其 `runs` 因本次选择增加 1。当前已经是 idle 时直接继续；否则切换到 idle。

**Requirements**：清除请求、扫描链表、更新计数和发起切换都处于本地中断保护范围。查找在有限遍历内结束，正确处理空链表、仅 idle、全部普通线程不可运行、idle 未入链及链表回绕。计数约束针对本次选择；调用线程挂起期间其他调度调用可以继续更新计数。

## proc_run

**Pre-Condition**：`current` 和目标 PCB 有效。目标不等于当前线程时，目标是可运行线程，其上下文、栈和恢复入口有效；目标 `pgdir` 非零时指向有效且按页对齐的 Sv39 根页表物理地址，为零时使用有效的 `boot_pgdir_pa`。相关页表具有切换所需的内核映射。进入时中断可以开启或关闭。

**Post-Condition**：切换到另一线程时，在交出控制权前使 `current` 和有效地址空间对应目标线程，并保存旧线程的续执行现场，使目标从保存位置或首次入口继续。旧线程以后从本次调用返回时，`current` 再次指向旧线程，且其进入本函数前的中断状态已恢复。

**Case 1**：目标等于当前线程时直接返回，保持 `current`、satp、上下文和中断状态不变。

**Case 2**：目标不同且页表根非零时，在同一中断保护范围内更新当前线程、启用目标的 Sv39 地址空间、使旧 TLB 翻译失效并切换上下文。

**Case 3**：目标不同且页表根为零时，按照 Case 2 切换，但采用启动页表。

**Requirements**：更新 `current`、satp、刷新 TLB、切换上下文的顺序必须保证目标不会在旧地址空间中执行。旧线程被重新调度后从自身的切换调用之后继续，再恢复自身的中断状态；不能提前把旧线程的中断标志应用到新线程。不在此函数修改 `runs` 或决定调度策略。

## switch_to

**Pre-Condition**：依 RISC-V 调用约定，a0 为 `from`、a1 为 `to`，两者指向有效且互不重叠的 `struct context`；`from` 可写，`to` 包含可恢复的栈和续执行地址。调用者已完成页表切换并保持本地中断关闭。

**Post-Condition**：旧线程的 ra、sp、s0–s11 已按结构体布局保存到 `from`，目标对应寄存器已从 `to` 恢复，执行流转到目标的续执行位置。旧线程以后被恢复时，可从原切换调用之后继续；首次执行的线程进入预置入口。

**Requirements**：使用 RV64 寄存器宽度，偏移与 `struct context` 一致，共保存、恢复 14 个寄存器。先完成旧现场保存，再恢复目标现场；读取目标上下文期间保留可用的目标地址。函数只切换现场，不选择线程、不修改 PCB 状态或 satp、不自行恢复中断。a0–a7、t0–t6 属于调用者保存寄存器；Trap 的完整现场由已有 Trap frame 机制负责。

## 验收要求

在兼容工具链环境中完成 clean 构建及原仓库 `make grade`，记录实际退出码、各项结果和总分。额外边界验证应覆盖链表回绕、idle 入链或未入链、唯一可运行线程、相同目标不切换、页表回退、不同地址空间、中断状态恢复和寄存器往返恢复。

复现命令见 [manual_demo.md](manual_demo.md)。`initproc` 打印完成后进入既有 `do_exit()` 的 `process exit!!` 占位逻辑属于当前 Lab4 的预期终点，不要求在模块三补写进程退出与资源回收。
````

#### 3. 对实现代码的理解

在 `proc.c` 中，`cpu_idle()` 反复检查 `current->need_resched`，有请求才进入调度器。`proc_run()` 对目标等于 current 的情况直接返回；实际切换时在中断保护区域写入 Sv39 模式和根页表物理页号，执行 `flush_tlb()`，再切换上下文。仓库中 `lsatp()` 遗留自 Sv32，不能直接用于此处的 RV64 Sv39。

```c
//LAB4 function3 2411645

// cpu_idle - the idle thread schedules only when a reschedule is requested.
void
cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

// proc_run - switch current, the address space, and the saved CPU context
// as one interrupt-protected operation.
void
proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        uintptr_t pgdir = proc->pgdir ? proc->pgdir : boot_pgdir_pa;
        // RV64 Sv39 uses satp[63:60] for MODE; lsatp() is Sv32-only.
        write_csr(satp, ((uintptr_t)SATP_MODE_SV39 << 60) |
                       (pgdir >> RISCV_PGSHIFT));
        flush_tlb();
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}
```

Sv39 的 `MODE` 位于 `satp[63:60]`，因此这里将值 8 左移 60 位，再拼接根页表物理页号。目标页表根为零时使用 `boot_pgdir_pa`。页表必须具有切换期间仍需访问的内核代码、栈和 PCB 映射，否则即使模式编码正确，也可能在交接现场的中途失去必要地址。

在 `sched.c` 中，扫描从当前普通线程的下一个节点开始并循环回绕；idle 节点和非 runnable 线程不作为普通候选。找不到普通候选时选择 idle。保护区采用保存原状态的 `local_intr_save()` / `local_intr_restore()`，所以嵌套调用不会把进入前已关闭的中断提前打开。

```c
//LAB4 function3 2411645

// schedule - scan cyclically after current, using idle only as a fallback.
void
schedule(void)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    current->need_resched = 0;

    list_entry_t *last = (current == idleproc) ? &proc_list : &current->list_link;
    list_entry_t *le = last;
    struct proc_struct *next = NULL;

    do
    {
        le = list_next(le);
        if (le != &proc_list)
        {
            struct proc_struct *proc = le2proc(le, list_link);
            // Support both a separate idle PCB and idle linked into proc_list.
            if (proc != idleproc && proc->state == PROC_RUNNABLE)
            {
                next = proc;
                break;
            }
        }
    } while (le != last);

    if (next == NULL)
    {
        next = idleproc;
    }
    next->runs++;
    if (next != current)
    {
        proc_run(next);
    }
    local_intr_restore(intr_flag);
}
```

循环的终点是查找起点，因此既能绕过链表头，也能在没有其他 runnable 线程时重新检查当前普通线程。idle 不参加普通线程的轮转，而是在所有普通线程都不可运行时接管 CPU。本次选中目标的 `runs` 增加 1；这个计数表示被选中运行的次数，不是消耗的时间片或实际 CPU 时长。

在 `switch.S` 中，先按连续的 8 字节槽位保存旧 `ra`、`sp`、`s0`–`s11`，再从目标上下文恢复这些寄存器，最后以恢复后的 `ra` 继续目标线程。旧线程被再次选中时执行流回到自己先前保存的位置；新线程的初始入口则来自 `copy_thread()` 建立的上下文。

```asm
//LAB4 function3 2411645

#include <riscv.h>

    .text
    .align 2
    .globl switch_to
    .type switch_to, @function
switch_to:
    # a0 = from, a1 = to; offsets match struct context in proc.h.
    STORE ra,  0 * REGBYTES(a0)
    STORE sp,  1 * REGBYTES(a0)
    STORE s0,  2 * REGBYTES(a0)
    STORE s1,  3 * REGBYTES(a0)
    STORE s2,  4 * REGBYTES(a0)
    STORE s3,  5 * REGBYTES(a0)
    STORE s4,  6 * REGBYTES(a0)
    STORE s5,  7 * REGBYTES(a0)
    STORE s6,  8 * REGBYTES(a0)
    STORE s7,  9 * REGBYTES(a0)
    STORE s8, 10 * REGBYTES(a0)
    STORE s9, 11 * REGBYTES(a0)
    STORE s10,12 * REGBYTES(a0)
    STORE s11,13 * REGBYTES(a0)

    LOAD ra,  0 * REGBYTES(a1)
    LOAD sp,  1 * REGBYTES(a1)
    LOAD s0,  2 * REGBYTES(a1)
    LOAD s1,  3 * REGBYTES(a1)
    LOAD s2,  4 * REGBYTES(a1)
    LOAD s3,  5 * REGBYTES(a1)
    LOAD s4,  6 * REGBYTES(a1)
    LOAD s5,  7 * REGBYTES(a1)
    LOAD s6,  8 * REGBYTES(a1)
    LOAD s7,  9 * REGBYTES(a1)
    LOAD s8, 10 * REGBYTES(a1)
    LOAD s9, 11 * REGBYTES(a1)
    LOAD s10,12 * REGBYTES(a1)
    LOAD s11,13 * REGBYTES(a1)
    ret
    .size switch_to, .-switch_to
```

`struct context` 共 14 个 8 字节字段，大小为 112 字节：`ra` 偏移为 0，`sp` 为 8，`s0` 为 16，依次到 `s11` 的 104。全部旧现场先存入 `a0` 指向的上下文，再从 `a1` 指向的目标读取；目标基址必须在所有装载完成前保持可用。恢复 `sp` 后，其余读取仍以 `a1` 为基址，因此不依赖旧栈继续访问上下文。

`ret` 依据已恢复的 `ra` 转移控制流。旧线程以后再次运行时，回到自己 `switch_to()` 的调用之后，逐层恢复本次 `proc_run()` 和 `schedule()` 进入前保存的中断状态。新线程首次运行则直接进入预置的 `forkret`，其后由 Trap 返回路径恢复相应的状态。不能在旧线程交出 CPU 之前，提前把旧线程的中断开关应用到新线程。

#### 4. 调试中发现的问题及解决

调试记录包括线程创建依赖缺陷、工具链兼容性和验证脚本问题。它们是在 AI 辅助实现及联调过程中实际遇到的问题，不能仅凭失败现象就归因于调度算法。

**问题一：首次运行恢复了无效栈指针。** 环境兼容问题解决后，评分中的 PMM、Process Create 为 OK，但 Schedule 为 WRONG，总分 20/30，且 init 线程未正常打印。排查 Trap 返回链后发现：`copy_thread()` 虽设置了 `context.sp`，但 `kernel_thread()` 清零的 Trap frame 中 `gpr.sp` 仍为零。创建测试只检查部分 PCB 字段，不能保证新线程真正执行成功；`RESTORE_ALL` 将该零值装入栈指针后，线程无法正常使用内核栈。

修复是在 `copy_thread()` 设置子线程返回值后补入：

```c
proc->tf->gpr.sp = esp ? esp : (uintptr_t)proc->tf;
```

非零 `esp` 使用调用者提供的初始栈；零值使用目标 Trap frame 的地址，线程使用该地址下方的内核栈空间。补齐后，新线程经过首次返回链可以执行 init 函数，原仓库评分达到 30/30。该修改单独归为模块二依赖修复，不扩展其余线程创建功能。

**问题二：汇编器不接受旧 CSR 名称。** 交互式 WSL 终端的 PATH 优先选择了较新的 RISC-V 工具链，汇编时报告 `unknown CSR 'sbadaddr'`。通过外部环境固定已有的 GCC 10.2 / Binutils 2.35.1 解决，保留仓库 Trap 汇编的原始写法。

**问题三：CRLF 导致评分脚本语法错误。** `tools/grade.sh` 使用 CRLF 换行，当前 shell 不能直接按预期解释。外部 `sh-lf` 包装器读取脚本，在 Linux 临时文件中转换为 LF，再交给 `/bin/sh` 执行，结束后清理临时文件。评分条件、仓库脚本字节和 Makefile 均保持不变。

**问题四：验证脚本并发读取日志时出现 ENODATA。** 在 WSL 的 Windows 挂载盘上边写 QEMU 日志边读取时，曾出现 `ENODATA`。验证脚本改为在 Linux 临时目录采集输出，进程结束后再保存到报告目录；该修复只涉及测试工具。

#### 5. 实际验证结果与复现

当前代码位于 `lab4`。验证环境为 WSL Ubuntu-22.04、GCC 10.2.0 / Binutils 2.35.1、QEMU 4.1.1 和已有 RISC-V GDB。在 PowerShell 中输入 `wsl -d Ubuntu-22.04`，进入 WSL Bash 后执行：

```bash
source '/mnt/d/整理归档/编译2/.lab4-env/activate.sh'
cd '/mnt/d/整理归档/编译2/OS-RISCV-ucore-lab4/lab4/code'
make clean
make -j2
make grade
python3 ../report/validate_module3.py
```

构建成功；基线 `kmalloc.c` 中已有整数转指针警告，原评分测试中也存在函数指针类型警告。原仓库 `make grade` 的实测结果如下，未修改评分用例：

```text
  -check PMM:                                OK
  -check Process Create:                     OK
  -check Schedule:                           OK
Total Score: 30/30
```

独立 QEMU 验证的关键输出为：

```text
[Module3 edges] empty/all-blocked queues, idle linked/unlinked: PASS
[Module3 edges] Sv39, TLB and interrupt restoration: PASS
[Module3 edges] ra/sp/s0-s11 across 16 round trips: PASS
[Module3 edges] current-only runnable and sleeping skip: PASS
[Module3 edges] circular selection, idle fallback, pgdir fallback: PASS
[Module3 edges] cpu_idle dispatch: PASS
[Module3 edges] ALL PASS
```

其中地址空间检查使用两个实际页表，让同一虚拟地址对应不同物理页，切换后读取各自数据；寄存器检查通过 16 次真实往返验证 `ra`、`sp` 和 `s0`–`s11`。这些测试使用独立 PCB 夹具检查模块三，另有原仓库测试验证线程创建到调度的完整链路。

| 验证内容 | 实际结果 | 日志 |
| --- | --- | --- |
| 当前源码编译链接 | 通过 | [`build.log`](report/validation/build.log) |
| 未注入额外测试的当前内核运行 | init 正常输出并到达既有退出占位逻辑 | [`original-kernel.log`](report/validation/original-kernel.log) |
| 原仓库 PMM、Process Create、Schedule 测试 | 全部 PASS | [`integration.log`](report/validation/integration.log) |
| 独立模块三边界测试 | ALL PASS | [`edges.log`](report/validation/edges.log) |
| 原仓库 `make grade` | 30/30 | [`grade.log`](report/validation/grade.log) |

原测试全部通过并打印 init 信息后，init 返回会进入 Lab4 已有的 `do_exit()` panic 占位逻辑，输出 `process exit!!`。这属于当前实验框架的预期结束点，不是本模块的调度失败。

人工演示命令和讲解顺序见 [`report/manual_demo.md`](report/manual_demo.md)。外部环境配置在工作区 `.lab4-env/` 中，需在每个新的 WSL Bash 终端重新启用；环境配置不会改动仓库源码、Makefile 或评分脚本。

## 五、实验知识点与 OS 原理的对应关系

| 实验中的知识点 | 对应的 OS 原理 | 含义、联系与差异 |
| --- | --- | --- |
| `page_insert()` / `page_remove()`、物理页引用计数 | 虚拟内存映射与页面生命周期 | 页表项表示虚拟页到物理页的映射，引用计数帮助判断物理页何时可回收；TLB 是地址翻译缓存，因此页表修改后还要使旧翻译失效。Lab4 实现基础映射维护，不等同于完整虚拟内存系统。 |
| `struct proc_struct`、内核线程创建与状态 | 进程控制块与进程生命周期 | PCB 把调度和资源管理所需状态集中起来；本阶段内核线程共享内核地址空间，未建立独立用户地址空间和完整的进程资源回收。 |
| `PROC_RUNNABLE` 与 `current` | 就绪态与运行态 | 理论模型常分别描述 ready 和 running；本框架用 `PROC_RUNNABLE` 同时表示两者，再用 `current` 区分正在使用 CPU 的线程。枚举中出现 sleeping、zombie，不代表本阶段已经实现完整阻塞与退出流程。 |
| `schedule()` 与 runnable 队列扫描 | 调度策略与就绪队列 | 调度器根据可运行状态选择下一执行对象。本实验按循环链表做简单协作式选择，没有优先级、时间片或公平性算法。idle 是无普通线程可运行时的后备线程。 |
| `proc_run()` 与 `switch_to()` | 进程上下文切换 | 操作系统必须保存旧执行流并恢复目标执行流。实验把策略、地址空间切换和寄存器搬运拆到不同函数；被调用者保存寄存器上下文与 Trap frame 的异常现场保存用途不同。 |
| `satp`、Sv39 与 `sfence.vma` | 分页地址转换和 TLB 一致性 | `satp` 指定分页模式及页表根，切换后需要确保硬件不继续使用过期翻译。本实验显式编码 RV64 Sv39，仓库的 `lsatp()` 则是 Sv32 遗留接口。 |
| `local_intr_save()` / `local_intr_restore()` | 临界区与互斥 | 单核上暂时屏蔽本地中断可避免调度状态更新被本地中断路径打断；保存原 SIE 状态可支持嵌套。它不能保护其他 hart，也不等价于通用锁。 |
| `context.sp`、`tf->gpr.sp` 和首次运行链 | 线程栈与控制流恢复 | `context.sp` 让汇编切换进入 `forkret`，Trap frame 的 `gpr.sp` 在 Trap 返回时成为实际栈指针。两个字段位于不同恢复阶段，必须分别有效。 |
| 协作调度与时钟中断 | 抢占与执行权交接 | 本实验的测试线程主动调用 `schedule()` 交出 CPU；时钟中断可以为抢占式调度提供触发源，当前代码尚未接入时间片策略。存在时钟中断并不代表已实现抢占调度。 |

## 六、OS 原理中重要但本实验未覆盖的知识点

1. **抢占式调度与公平性。** 实际内核常结合时钟中断、优先级、时间片或虚拟运行时间限制线程占用 CPU。本实验的链表扫描和主动让出不能提供这些调度保证。
2. **用户态进程与系统调用隔离。** 还需要用户页表、用户栈、权限检查、系统调用分发和安全地访问用户内存。当前 Lab4 主要运行共享内核地址空间的内核线程。
3. **进程退出与资源回收。** 需要状态转换为 zombie、通知父进程、等待回收，并释放页表、内核栈和 PCB。当前 `do_exit()` 仍是 panic 占位实现。
4. **多核调度与同步。** 关闭本地中断无法阻止其他 hart 并发访问。多核系统需要运行队列锁、原子操作、内存顺序和核间协调。
5. **按需分页、缺页恢复与页面置换。** 页映射维护是基础，完整机制还要处理缺页原因、分配页面、权限与数据来源，必要时进行页面置换和换入换出。
6. **进程间通信与阻塞式 I/O。** 管道、消息队列、设备请求等机制需要数据传递、等待队列和完成通知，再与线程阻塞、唤醒及调度配合。当前实验主要验证线程执行权交接，没有建立这些通信与设备服务流程。
7. **同步原语与死锁管理。** 互斥锁、信号量、条件变量和死锁处理提供比短暂关闭本地中断更普遍的并发控制能力，超出本实验调度模块范围。

## 七、Challenge

### 1. `local_intr_save(intr_flag)` / `local_intr_restore(intr_flag)` 如何实现开关中断

这一对机制分三层实现（`code/kern/sync/sync.h:8-26`、`code/kern/driver/intr.c:4-8`、`code/libs/riscv.h:210-226`）：

- **底层 CSR 操作**：RISC-V 的 `sstatus` 寄存器中 SIE 位（`SSTATUS_SIE = 0x2`，第 1 位）是 S 态中断使能总开关。`intr_enable()` 通过 `csrrs` 指令置位它，`intr_disable()` 通过 `csrrc` 指令清除它。
- **`__intr_save()`**：先读 `sstatus` 检查 SIE 位当前是否为 1；若为 1，调用 `intr_disable()` 关闭中断并返回 1；若本来已关闭，直接返回 0。
- **`__intr_restore(flag)`**：仅当 `flag == 1`（即进入临界区前中断处于开启状态）时才调用 `intr_enable()` 重新开启。

其关键设计在于它不是无条件地开或关，而是"保存旧状态 → 关闭中断 → 按旧状态恢复"：

```c
local_intr_save(intr_flag);    // 记录进入前的 SIE 状态，并关闭中断
    /* 临界区：不会被时钟中断等打断 */
local_intr_restore(intr_flag); // 仅当进入前是开启状态时才恢复开启
```

这带来两个好处：

1. **支持嵌套**：若调用者本来就处于关中断状态（例如中断处理函数中再调用 `alloc_pages()`），restore 时不会错误地把中断提前打开，嵌套的临界区各自保存自己的状态。
2. **保证临界区原子性**：在修改空闲页链表、进程链表等共享数据结构期间，本地中断（尤其是时钟中断）无法打断，避免了不一致的中间状态被其他执行路径看到。

注意 `local_intr_save` 是宏（`do { x = __intr_save(); } while (0)`），`intr_flag` 是调用者栈上的局部变量，用于保存"旧状态"。这一机制只屏蔽本 hart 的中断，不等价于多核意义上的锁。

### 2. 页表项查找与分页模式

#### 不同分页模式的工作原理

三种模式都是 RISC-V 定义的基于 `satp` 寄存器的分页方案，基础页大小均为 4 KiB，区别在于**页表级数和虚拟地址宽度**：

| 模式 | 页表级数 | 虚拟地址位宽 | 每级索引位宽 | satp MODE |
| --- | --- | --- | --- | --- |
| Sv32 | 2 | 32 位 | 10 + 10 | 1 |
| Sv39 | 3 | 39 位 | 9 + 9 + 9 | 8 |
| Sv48 | 4 | 48 位 | 9 + 9 + 9 + 9 | 9 |

三者的共同工作原理：都是**多级基树（radix tree）结构的页表**。虚拟地址低 12 位是基础页内偏移，其余位按层切成若干段，作为各级页表的索引；Sv39/Sv48 每页有 512 项，Sv32 有 1024 项。非叶子表项的 PPN 指向下一级页表，叶子表项指向映射的物理页。MMU 从 `satp` 中的根页表物理页号出发逐级查表；叶子也可以出现在较高层，形成大页映射。

级数越多，基础页映射的页表遍历可能需要更多访存，TLB 缓存可以缓解这一开销。Sv32 面向 32 位系统（页表项 4 字节），Sv39/Sv48 面向 64 位系统（页表项 8 字节）；Sv39 和 Sv48 的高位虚拟地址还必须分别是第 38 位和第 47 位的符号扩展。本实验使用 Sv39，地址被划分为 VPN[2](38:30) → VPN[1](29:21) → VPN[0](20:12) → offset(11:0)。

#### `get_pte()` 中两段相似代码的原因

`get_pte()`（`code/kern/mm/pmm.c:232-261`）在 Sv39 下需要走三级页表，其中**中间两级（PGD 层和 PMD 层）要做的是完全同构的一件事**：

> 取出本级的页表项 → 若 `PTE_V` 无效，按 `create` 决定返回或分配下一级页表 → 引用计数置 1、清零 → 把新页 PPN 写入本级表项 → 进入下一级。

代码对新建的非叶子表项写入 `PTE_U | PTE_V`，未设置 R/W/X。需要注意，RISC-V 规范对非叶子表项要求 U、A、D 保留位为零，不能把此处设置 `PTE_U` 视为规范要求。

第一段（`pmm.c:234-246`）对根页表的 `PDX1(la)` 项执行该逻辑，第二段（`pmm.c:247-259`）对中间级页表的 `PDX0(la)` 项执行该逻辑，最后的 `return`（`pmm.c:260`）则是纯查找叶子 PTE（`PTX(la)`），不含分配逻辑。两段相像的根本原因是：**多级页表本身就是一棵每层操作完全相同的自相似树**，"处理一个中间层"的逻辑被手工展开了——本质上相当于把"对每一个中间层循环一次"写成了平铺的代码。

结合三种模式的异同就看得更清楚：

- **Sv32** 有 2 级页表，若查找到最低级基础页表，需要处理 1 个中间层，每级索引为 10 位；
- **Sv39** 有 3 级页表，中间层 2 层，因此需要两段相似的代码（本实验的情况）；
- **Sv48** 有 4 级页表，查找到最低级基础页表需要处理 3 个中间层。

本实验的 `get_pte()` 假设沿非叶子项一直走到最低级，因而 Sv39 有两段中间层处理。一般分页实现还需要识别较高层的叶子项，不能把它当成下一级页表。支持 Sv48 除了增加一级遍历，还要适配地址合法性、索引和 `satp` 模式等。

#### `get_pte()` 将查找与分配合并是否合适

**合并写法的好处（现状的合理性）**：

- 调用方简洁：`page_insert()`、`boot_map_segment()` 传 `create = 1`，`get_page()`、`page_remove()` 传 `create = 0`，两种需求共用一个入口，避免把冗长的逐级分配逻辑复制到每个需要建立映射的地方。
- "查找"与"按需创建"在语义和实现上始终保持一致，不会出现两套遍历逻辑行为分叉的问题。

**合并写法的代价**：

- 违背单一职责原则：`create` 是典型的 flag 参数，函数实际包含"walk 页表"和"分配页表页"两个职责，靠布尔值切换，可读性下降。
- 返回值需要结合 `create` 理解：`create = 0` 时 `NULL` 表示中间页表路径缺失；`create = 1` 时表示需要的页表页分配失败。返回非空指针只说明末级页表项存在，该项本身仍可能无效。
- 一个入口同时负责遍历和按需分配，调用者需要理解参数对副作用的影响；`create = 0` 已可进行不分配页表的查询。

**是否值得拆开**：在本实验规模下合并是可以接受的折中。也可以提供只查询的 `walk_pte()` 和允许创建的 `ensure_pte()` 两个接口，并共享逐级遍历的内部逻辑；这样调用方更容易看出是否会分配。若将来需要更细的错误处理，还可以返回明确的状态码。拆分会增加接口和实现复杂度，因此是否采用取决于后续功能的需要。
