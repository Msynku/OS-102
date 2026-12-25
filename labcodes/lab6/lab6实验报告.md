# lab6 进程调度 实验报告

> 实验日期：2026-12-07 至 2026-12-08

### 小组成员及分工

| 姓名 | 学号 | 负责模块 |
| --- | --- | --- |
| 唐源 | 2411938 | Round Robin 调度：运行队列初始化、链表入队与出队、队首选择、时间片更新，以及相关内存依赖的检查 |
| 马诗渊 | 2413905 | 调度框架准备：`alloc_proc` 调度字段初始化、时钟中断更新，以及进程创建、唤醒和系统调用的衔接 |
| 颜国庄 | 2413140 | Stride 调度：斜堆比较与维护、优先级步长、溢出处理，以及调度框架接入和测试集成 |

接口检查、运行结果分析和报告整理为小组共同任务。

## 一、整体逻辑线理解

Lab 5 已经能够创建用户进程、通过系统调用进入内核，并完成 `fork`、`wait`、`exit` 等生命周期操作。Lab 6 在这些机制上进一步解决的问题是：**当多个进程同时处于可运行状态时，内核应当如何分配 CPU，以及如何让不同调度策略共用同一套调度流程。**

本实验按照“恢复前序基础 → 更新 PCB 和时钟中断 → 建立统一调度框架 → 实现 RR → 实现并切换 Stride → 运行验证”的顺序展开。对应的启动与执行关系如下：

```text
kern_init
  ├─ pmm_init / vmm_init        建立物理内存和用户地址空间基础
  ├─ sched_init                选择调度类，初始化运行队列
  ├─ proc_init                 创建 idleproc 与 initproc
  │    └─ init_main → user_main → kernel_execve(priority)
  ├─ clock_init / intr_enable  开启周期时钟中断
  └─ cpu_idle → schedule
       ├─ enqueue(current)     当前进程仍可运行时重新入队
       ├─ pick_next()          由具体策略选择下一进程
       ├─ dequeue(next)        将选中进程从等待队列移除
       └─ proc_run → switch_to 切换执行上下文
```

本次保留 RR 和 Stride 两个调度类，默认选择 Stride。RR 让各个持续可运行的进程按队列顺序轮转；Stride 则让优先级较高的进程在长期运行中获得更多时间片。两者使用相同的调度入口，区别集中在运行队列的组织方式和 `pick_next` 的选择规则。

---

## 二、各功能模块核心函数理解

### 模块一：调度器框架准备与前后版本衔接

#### 1. `alloc_proc()`：先建立确定的初始状态，再交给调度器

`alloc_proc()` 位于 `kern/process/proc.c`。它先分配并清零 PCB，保留前序实验对 `state`、`pid`、`pgdir` 等字段的初始化，再补充 Lab 6 使用的字段：

| 字段 | 初始值或操作 | 作用 |
| --- | --- | --- |
| `rq` | `NULL` | 新进程尚不属于任何运行队列 |
| `run_link` | `list_init` | 建立可独立入队的双向循环链表节点 |
| `time_slice` | `0` | 首次入队时由调度器分配有效时间片 |
| `lab6_run_pool` | `skew_heap_init` | 清空斜堆节点的父、左、右指针 |
| `lab6_stride` | `0` | 初始化 Stride 的累计调度值 |
| `lab6_priority` | `1` | 给出有效默认权重，避免默认零优先级 |

其中，链表节点不能只依赖 `memset`。双向循环链表的空节点需要前后指针指向自身，零指针不满足该不变量。初始化也不能提前把进程加入队列，因为此时进程可能还没有内核栈、页表和完整的首次运行现场。

#### 2. `interrupt_handler()`：让时间片随时钟节拍消耗

在 `IRQ_S_TIMER` 分支中，代码调用 `clock_set_next_event()` 安排下一次时钟事件；当 `current != NULL` 时，调用 `sched_class_proc_tick(current)`，并递增 `ticks`。具体如何消耗时间片由当前调度类决定。

这样处理的目的，是避免在 Trap 模块中直接写入 RR 或 Stride 的内部算法。时钟中断只负责提供节拍，调度类负责更新 `time_slice` 和 `need_resched`。当前时间片耗尽后，并不是在任意中断位置立刻切换，而是设置重新调度请求，由允许调度的返回路径执行 `schedule()`。

#### 3. `struct sched_class`：把通用流程和具体策略分开

| 成员 | 功能 | 主要调用时机 |
| --- | --- | --- |
| `name` | 调度类名称 | 初始化后打印当前策略 |
| `init` | 初始化运行队列 | `sched_init()` |
| `enqueue` | 将可运行进程加入队列 | 进程被唤醒，或当前进程重新参与调度 |
| `dequeue` | 从运行队列移除进程 | `schedule()` 选中下一进程后 |
| `pick_next` | 选择下一可运行进程 | 每次执行 `schedule()` 时 |
| `proc_tick` | 消耗时间片并请求重新调度 | 时钟中断经框架转交时 |

采用函数指针后，`schedule()` 不需要知道队列底层是链表还是斜堆，也不需要分别实现一份 RR 流程和一份 Stride 流程。增加策略时，只要实现接口、定义调度类，再在初始化处选择它即可。

#### 4. `struct run_queue` 与 Lab 5 的差别

本组 Lab 5 的 `schedule()` 直接遍历 `proc_list`，选择状态为 `PROC_RUNNABLE` 的进程。Lab 6 将可运行进程单独组织到 `struct run_queue` 中，由调度类管理。

`struct run_queue` 保存进程数 `proc_num` 和时间片上限 `max_time_slice`。RR 使用 `run_list` 从队尾入队、从队首选进程。Stride 使用 `lab6_run_pool` 保存斜堆根，从堆顶选出累计值最小的进程。

#### 5. `sched_init()`、`wakeup_proc()` 与 `schedule()`

`sched_init()` 在 `proc_init()` 之前执行，先确定当前调度类，令 `rq` 指向静态运行队列，设置时间片上限并调用该类的 `init()`。这保证后续创建进程、调用 `wakeup_proc()` 时，已经有可用队列。

`wakeup_proc()` 不只是将进程状态改为 `PROC_RUNNABLE`，还需要在目标不是 `current` 时调用调度类的入队接口。这样，刚创建或从等待中被唤醒的进程才会出现在下一次选择范围内。对于已经可运行的进程，代码给出警告，避免重复入队。

`schedule()` 的关键步骤是：

1. 保存中断状态并关闭本核中断，清除当前进程的 `need_resched`。
2. 当前进程仍是 `PROC_RUNNABLE` 时，将其重新加入运行队列；框架会排除 `idleproc`。
3. 通过 `pick_next()` 选出下一进程，并通过 `dequeue()` 将其移出等待队列。
4. 队列为空时选择 `idleproc`；更新运行次数，必要时调用 `proc_run(next)`。
5. 返回相应执行现场后恢复保存的中断状态。

与 Lab 5 相比，变化最大的共同函数就是 `schedule()`：原来在全局进程表中自行搜索，现在通过调度类选择。如果仍沿用旧实现，即使写好了 RR、Stride 接口，系统也不会真正使用这些接口，优先级和时间片队列都无法按预期生效。

`need_resched` 是“需要重新选择进程”的请求标记，不是进程是否可运行的状态。时间片耗尽、主动 `yield` 等情况可以置位该标记；进程的 `state` 则决定重新调度时是否应再次入队。

#### 6. 一次时钟抢占的完整流程

```text
当前用户进程运行
  ↓ 时钟中断
__alltraps → trap → interrupt_handler
  ↓ IRQ_S_TIMER
clock_set_next_event + ticks 更新
  ↓
sched_class_proc_tick(current)
  ├─ 普通进程：当前调度类的 proc_tick
  │    └─ time_slice 递减，耗尽后 need_resched = 1
  └─ idleproc：框架直接请求重新调度
  ↓ 返回用户态前检查 need_resched
schedule
  ↓ 当前进程仍可运行则 enqueue
pick_next → dequeue → proc_run → switch_to
  ↓
恢复所选进程的执行现场
```

### 模块二：Round Robin 调度算法

RR 使用双向循环链表组织可运行进程。`run_list` 是队列头，`run_link` 是进程嵌入的节点，`le2proc()` 用于从节点找回 PCB。

- **`RR_init()`**：初始化空链表，令 `proc_num = 0`，设置 `max_time_slice = MAX_TIME_SLICE`，并将未使用的斜堆根置空。本次 `MAX_TIME_SLICE` 为 5 个节拍。
- **`RR_enqueue()`**：先断言进程不是 `idleproc`、不属于其他队列，且链表节点为空；通过 `list_add_before(&rq->run_list, ...)` 插到队尾。当剩余时间片小于等于 0，或大于队列上限时，重新设置为最大时间片；仍有效的剩余时间片予以保留。最后同步 `rq` 和 `proc_num`。
- **`RR_dequeue()`**：检查归属和队列计数，通过 `list_del_init()` 移除并重新初始化节点，清空进程的 `rq`，减少队列数量。节点恢复空状态后才能安全再次入队。
- **`RR_pick_next()`**：空队列返回 `NULL`；否则返回链表的第一个进程。它只选择，不负责出队，避免与框架后续的 `dequeue()` 重复删除。
- **`RR_proc_tick()`**：时间片大于 0 时递减；时间片为 0 时设置 `need_resched`。这样不会把正常耗尽的时间片继续减成负数。

`default_sched_class` 将这五个接口连接起来，名称为 `RR_scheduler`。队列节点、所属队列和进程数量必须同步维护；其中任一项遗漏，都可能在下一次调度时表现为重复节点、错误计数或无法选择进程。

### 模块三：Stride Scheduling 调度算法

Stride 将 `lab6_priority` 解释为权重，数值越大，期望获得的 CPU 份额越大。定义 `BIG_STRIDE = 0x7FFFFFFF`，每次选择累计值最小的进程，并将其累计值增加约 `BIG_STRIDE / priority`。权重大的进程步长更小，因此会更快再次成为最小值。

本次采用 `libs/skew_heap.h` 提供的斜堆：

- **`proc_stride_comp_f()`**：将两个斜堆节点转换为进程，计算 `(int32_t)(a_stride - b_stride)`，按负、零、正分别返回 `-1`、`0`、`1`。不能把无符号减法结果直接当作普通大小比较，也不能返回任意负数，因为现有斜堆接口按 `comp(a, b) == -1` 判断先后。
- **`stride_init()`**：设置空斜堆、零进程数和时间片上限，同时初始化通用链表头。
- **`stride_enqueue()`**：检查进程未入队，修正无效时间片，通过 `skew_heap_insert()` 插入节点，并保存返回的新堆根；再同步队列归属和计数。
- **`stride_dequeue()`**：调用 `skew_heap_remove()` 后保存新根，重新初始化移出的节点，清空归属并减少数量。
- **`stride_pick_next()`**：空堆返回 `NULL`；非空时堆根对应当前最小累计值进程，增加其步长后返回。框架随后立即将其出队，避免它继续作为修改过键值的节点留在等待堆中。
- **`stride_proc_tick()`**：与 RR 一样维护等长时间片和重新调度标记。Stride 的比例来自被选择次数的不同，不是给高优先级进程设置更长的单次时间片。

优先级为 0 时按 1 处理，避免除零；对于大于 `BIG_STRIDE` 的权重，整数除法可能产生零步长，因此将步长下限设为 1，保证累计值仍然前进。

**关于溢出：** `uint32_t` 累计值允许自然回绕，以有符号差值判断相对先后。但这一判断有前提：待比较累计值的实际差应小于半个无符号数范围。它不是对任意两个回绕数都成立的全局大小排序。本次沿用实验的有限权重、持续运行场景；对于长期休眠后重新加入、极端权重或任意初始值的通用调度器，还需要进一步设计累计值基准和归一化策略。

**为什么长期份额与优先级成正比：** 设进程 `i` 的权重为 `p_i`，步长近似为 `B / p_i`，被选择 `n_i` 次后的累计增量近似为 `n_i × B / p_i`。调度器总是优先选择累计值较小的进程，因此在各进程持续可运行、时间片长度一致并运行足够久时，各进程累计值会保持在相近范围，于是有：

```text
n_i × B / p_i ≈ n_j × B / p_j
⇒ n_i / n_j ≈ p_i / p_j
⇒ CPU 时间份额约为 p_i / Σp
```

初始累计值、整数除法、时间片粒度和阻塞行为都会引入误差，所以这是长期比例关系，不能要求任意短时间窗口都严格满足整数比例。

### 调度算法切换与 RR 拓展思考

Makefile 通过 `SCHED=rr` 添加 `SCHED_RR` 编译宏；`sched_init()` 在该宏存在时选择 `default_sched_class`，否则选择 `stride_sched_class`。切换时先 `make clean`，避免复用按另一种策略编译的旧对象文件。新增其他策略时，应实现同样的五项接口、声明调度类并添加选择入口，而不必重写 Trap 和上下文切换代码。

RR 的优点是实现简单、运行顺序清楚，对持续可运行进程提供轮流执行的机会；缺点是没有权重区分，也不了解作业长度、交互需求或截止期。时间片太小会增加调度和切换开销，太大则降低响应速度。若一个调度周期中有多个进程等待，大时间片也会增加后续进程等待首次响应的时间。

如果要支持优先级 RR，提示词必须明确“优先级”采用哪种语义。例如可以使用多级 RR 队列：同级轮转、优先选择高等级、辅以老化避免饥饿；也可以实现按权重轮转。两者的公平性不同，不能只写“加入优先级”而不规定跨级选择、权重更新和饥饿处理规则。本次 RR 没有实现这些扩展。

当前实现面向单核。`local_intr_save/restore` 只能阻止本核中断，不能阻止其他 CPU 同时修改队列。如果要支持多核，提示词还应要求运行队列锁、锁顺序、进程归属唯一性、跨核唤醒、迁移和负载均衡，以及每核 `current` 等状态的管理；不能把“关中断”直接等同于多核互斥。

---

## 三、每个练习的 spec 与规范提示词

各练习的提示词按课程要求分成四段，分别列出任务、依赖、接口和行为约束。

### 练习一 A：更新 `alloc_proc()`

**Spec 要点：** 保留前序初始化；内存分配失败返回 `NULL`；成功返回的 PCB 具有确定的调度初值，但尚未入队。节点、队列归属和默认权重必须与当前结构定义一致。

```text
[PROMPT]
任务：修改 kern/process/proc.c 的 alloc_proc()，完成 RISC-V uCore
Lab6 的调度字段初始化。
保留前序实验的 PCB 初始化和错误返回逻辑，不重写整个进程管理模块。
保留 lab6 function1-1 注释，将 YOUR CODE 替换为 2413905。

[RELY]
以 kern/process/proc.h 的 struct proc_struct 为准。
既有 alloc_proc 使用 kmalloc 分配 PCB，用 memset 清零，设置
state=PROC_UNINIT、pid=-1、pgdir=boot_pgdir_pa。
Lab6 字段为 rq、run_link、time_slice、lab6_run_pool、lab6_stride、
lab6_priority。可使用 list_init、skew_heap_init，不改变字段类型。

[GUARANTEE]
必须更新的接口：static struct proc_struct *alloc_proc(void);
不得修改现有对外函数签名，不得在 alloc_proc 内调用入队或唤醒函数。

[SPECIFICATION]
alloc_proc:
Pre-Condition：内存分配接口已初始化，函数可能分配失败。
Case 1：kmalloc 失败，返回 NULL，不访问空指针。
Case 2：分配成功，保留原字段初始化，并令 rq=NULL、time_slice=0、
lab6_stride=0、lab6_priority=1；初始化 run_link 和 lab6_run_pool。
Post-Condition：返回的 PCB 没有归属运行队列；链表节点为空循环节点，
斜堆节点的 parent/left/right 为空；前序字段仍满足原有约定。
Requirements：不能用全零内存替代 list_init；不能提前改变进程状态为
RUNNABLE。完成后检查 do_fork 到 wakeup_proc 的衔接并进行编译检查。
```

### 练习一 B：更新时钟中断

**Spec 要点：** 定时事件持续触发，时钟计数持续更新，当前进程存在时转交统一调度节拍接口；不在中断函数内写死策略，不保留早期实验的定时终止代码。

```text
[PROMPT]
任务：修改 kern/trap/trap.c 的 interrupt_handler()，完成 Lab6
时钟中断更新。直接修改实际文件，保留异常处理及其他中断分支。
保留 lab6 function1-2 注释，将 YOUR CODE 替换为 2413905。

[RELY]
trapframe.cause 的最高位用于区分中断；IRQ_S_TIMER 表示 S 态定时中断。
clock_set_next_event() 安排下一事件；ticks 是时钟计数。
current 是当前 PCB，可能为 NULL；sched_class_proc_tick(current)
由 kern/schedule/sched.c 提供，并处理 idleproc 的特殊情况。
trap() 在返回用户态前检查 need_resched，必要时执行 schedule()。

[GUARANTEE]
必须更新：void interrupt_handler(struct trapframe *tf);
可补充必要头文件；保持现有外部接口和其他分支行为。

[SPECIFICATION]
Pre-Condition：tf 指向有效的中断帧。
Case 1：IRQ_S_TIMER，重新设置时钟事件，更新 ticks；current 非空时
调用 sched_class_proc_tick(current)，为空时跳过进程节拍处理。
Case 2：其他中断原因，保留现有处理方式。
Post-Condition：后续时钟能够继续触发；时间片和重新调度标记由调度类维护。
Requirements：不直接实现 RR/Stride；不无条件在中断内部调用 schedule；
删除仅用于早期时钟实验的 100 ticks 后 EOT panic，即使定义 DEBUG_GRADE
也不能提前结束 Lab6。以评分宏开启的构建和 priority 运行共同验收。
```

### 练习一补充：把 `schedule()` 接入调度类

**Spec 要点：** 唤醒和重新调度必须同步维护可运行队列；当前运行进程与等待队列中的进程分开管理；无任务时由 idle 兜底。

```text
[PROMPT]
任务：在 kern/schedule/sched.c 中保留已有调度框架，补齐 schedule()，
检查 sched_init()、wakeup_proc() 与新调度类衔接。直接修改实际文件。

[RELY]
sched_class 提供 enqueue/dequeue/pick_next/init/proc_tick；rq 为运行队列。
sched_class_enqueue 会排除 idleproc。proc_run 完成真实上下文切换。
local_intr_save/restore 用于本次单核临界区。默认选择 stride_sched_class，
定义 SCHED_RR 时选择 default_sched_class。

[GUARANTEE]
void sched_init(void);
void wakeup_proc(struct proc_struct *proc);
void schedule(void);
不修改进程状态常量或 proc_run 接口。

[SPECIFICATION]
schedule：保存中断状态并关闭本核中断；清除 need_resched；当前进程
仍为 RUNNABLE 时经框架重新入队；调用 pick_next，选中后 dequeue；
为空则选择 idleproc；更新 runs，必要时 proc_run，最后恢复中断状态。
wakeup_proc：禁止唤醒 ZOMBIE；由非 RUNNABLE 转为 RUNNABLE 时清除
wait_state，并在目标不是 current 时入队；已 RUNNABLE 时不重复入队。
sched_init：必须在创建进程前初始化队列并绑定选定调度类。
验收：检查每个入队/出队路径，确认不再沿 proc_list 执行旧的策略选择。
```

### 练习二：Round Robin 调度

**Spec 要点：** 队尾入队、队首选择；选择不等于删除；有效剩余时间片保留，无效或耗尽时重置；修改队列时同步维护节点、归属和计数。

```text
[PROMPT]
任务：在 kern/schedule/default_sched.c 标记位置实现完整 RR 调度模块，
保留已有 include 和框架接口。
保留 lab6 function2 注释，将 YOUR CODE 替换为 2411938。
不得修改测试、评分期望或用固定返回值代替真实队列操作。

[RELY]
struct run_queue 含 run_list、proc_num、max_time_slice、lab6_run_pool。
struct proc_struct 含 rq、run_link、time_slice、need_resched。
MAX_TIME_SLICE 在 sched.h 中定义；使用 list_init、list_empty、
list_add_before、list_del_init、list_next、le2proc、assert。
框架保证单核队列修改位于相应临界区，并在 pick_next 后调用 dequeue。

[GUARANTEE]
static void RR_init(struct run_queue *rq);
static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *RR_pick_next(struct run_queue *rq);
static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);
定义全局 default_sched_class，name="RR_scheduler"，绑定以上五个接口。

[SPECIFICATION]
RR_init:
Pre：rq 有效；Post：run_list 为空循环链表，proc_num=0，斜堆根=NULL，
max_time_slice=MAX_TIME_SLICE。
RR_enqueue:
Pre：proc 不是 idleproc，rq 归属为空，run_link 是空节点。
Case 1：time_slice<=0 或超过上限，重置为队列上限。
Case 2：剩余时间片有效，保留原值。
Post：节点加入队尾，proc->rq=rq，proc_num 加一；重复入队触发断言。
RR_dequeue:
Pre：进程属于该队列、节点非空、计数大于0。
Post：list_del_init，清空归属，计数减一。
RR_pick_next:
Case 1：空队列返回 NULL；Case 2：返回队首 PCB，不删除节点。
RR_proc_tick:
Case 1：时间片大于0则递减；Case 2：时间片为0则置 need_resched=1。
不得把已耗尽的时间片继续减成负数。
Requirements：使用断言检查非法队列操作；idleproc 由框架处理。
验收空队列、轮转顺序、时间片边界、出队后再次入队，并运行 make grade。
```

### 练习三：Stride Scheduling 调度

**Spec 要点：** 用斜堆选择最小累计值；按优先级增加步长；维护队列根和进程归属；明确处理零权重、零步长与回绕比较的前提。

```text
[PROMPT]
任务：在 kern/schedule/default_sched_stride.c 实现基于斜堆的 Stride
调度模块，并检查 sched_init 的策略选择。请直接修改实际文件。
保留 lab6 function3 注释，将 YOUR CODE 替换为 2413140。
沿用 priority 的统计公式和原有评分标准。

[RELY]
proc 的 lab6_stride/lab6_priority 为 uint32_t；lab6_run_pool 是嵌入节点。
rq->lab6_run_pool 是堆根，另有 proc_num、max_time_slice 和 run_list。
skew_heap_insert/remove 均返回新堆根；skew_heap_init 清空节点。
le2proc(node, lab6_run_pool) 可恢复 PCB。现有斜堆按 comp(a,b)==-1
选择较小节点，故比较器应规范返回 -1、0、1。
pick_next 返回后，框架立即 dequeue，再运行所选进程。

[GUARANTEE]
static int proc_stride_comp_f(void *a, void *b);
static void stride_init(struct run_queue *rq);
static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *stride_pick_next(struct run_queue *rq);
static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc);
定义 stride_sched_class，name="stride_scheduler"，绑定上述调度接口。

[SPECIFICATION]
比较器：对两个累计值作 uint32_t 差，再转换为 int32_t 判断相对先后；
说明差值小于半范围的适用前提，不声称能够比较任意回绕历史。
stride_init：初始化通用链表、空堆、零计数和 MAX_TIME_SLICE 上限。
stride_enqueue：断言不是 idleproc 且未入队；修正无效时间片；插入斜堆
并保存新根；设置 rq 归属，计数加一。
stride_dequeue：检查归属和计数；删除节点并保存新根；重置节点，清空
归属，计数减一。
stride_pick_next：空堆返回 NULL；否则取得堆根进程，定义
BIG_STRIDE=0x7FFFFFFF，按 max(1, BIG_STRIDE / effective_priority)
增加累计值后返回。零优先级的 effective_priority 取1。
stride_proc_tick：与 RR 相同，递减正时间片，耗尽后请求重新调度。
Requirements：队列根、归属和数量必须同步；不在选择接口中重复出队。
验收：原有 RR/Stride 注入测试、零优先级、极大权重、回绕比较、任意
节点删除，以及长期比例测试。QEMU 中运行 priority 并保留原始计数，
将结果与理论权重比较，不把短期波动直接解释成算法完全正确或错误。
```

---

## 四、AI 生成代码与集成调试中出现的问题

### 1. 只检查 Lab 6 空缺，还不足以构成可运行系统

原始 Lab 6 压缩包除调度器外，还保留了前序内存管理、进程管理、系统调用和现场恢复的待补位置。若只实现 RR 和 Stride，编译或运行仍会缺少基础能力。

处理时先恢复前序依赖，再检查与当前 PCB、页表接口、堆分配统计及返回路径是否一致。由于不同版本的头文件依赖不完全相同，编译检查还发现 `trap.c` 和 `pmm.c` 需要显式包含 `proc.h`，否则对 `current` 等符号的引用没有声明。补充依赖后再进行整体对象编译，而不是只检查两个调度器文件。

### 2. 评分脚本隐藏 GDB 错误，QEMU 被过早终止

**现象：** 首次评分很快结束，显示 `no $qemu_out` 和 `Total Score: 0/5`。打开详细输出后，看到 QEMU 约 1 秒后收到终止信号。

**定位：** 原评分流程以 `-S` 暂停 QEMU，随后依赖 GDB 连接并执行 `continue`；GDB 标准输出和错误又被重定向到空设备。无论 GDB 是否正常完成，后续代码都会终止 QEMU。因此，“没有串口输出”首先是启动和调试衔接问题，不能直接解释为调度器测试断言失败。现有截图不足以进一步认定某一个具体 GDB 配置项就是根因。

**处理：** 将自动评分的启动部分改为 `tools/run_grade_qemu.py` 直接启动 QEMU，不再依赖 GDB 继续执行。它等待内核的 `init check memory pass.` 完成标记，发现 panic、进程退出或超过 30 秒时显示错误及串口输出，并回收 QEMU 进程。

评分脚本只调整 QEMU 的启动和串口输出采集，仍使用原有测试和计分规则。

### 3. `DEBUG_GRADE` 下残留 100 ticks 主动 panic

**现象：** QEMU 能够启动并通过部分检查，但打印：

```text
100 ticks
End of Test.
kernel panic at kern/trap/trap.c:27:
    EOT: kernel seems ok.
```

随后评分缺少 `all user-mode processes have quit.` 和 `init check memory pass.`，得到 30/60。

**原因：** 前序时钟演示保留了 `print_ticks()`；定义 `DEBUG_GRADE` 时，它在 100 ticks 后主动 panic。Lab 6 的 `priority` 原本就需要运行约 2 秒，提前结束自然无法完成退出和内存检查。这是实验阶段变化后遗漏的终止条件，不是期望保留的内核保护行为。

**处理：** 删除早期演示的定时终止辅助逻辑，保留下一时钟事件、`ticks` 递增和调度节拍转交。随后在 `DEBUG_GRADE` 与 `priority` 选择宏同时启用的条件下重新编译，避免仅在普通构建中检查、却漏掉评分分支。

### 4. 短时间测量得到 `1 2 2 3 3`

**现象：** 移除主动终止后，用户进程可以全部退出，评分也已达到 60/60，但原先约 2 秒的运行中，`sched result` 为 `1 2 2 3 3`，并未显示理想的整数比例。

**分析：** 新建进程的默认优先级为 1，而 Stride 在选中进程时就增加累计值；子进程首次运行后才通过系统调用设置为各自的 1～5。因此，首次调度的计费会带来启动偏差。有限时间片和以开机时钟为基准的停止条件也使短窗口不等同于纯粹的长期稳态测量。

直接编译真实 Stride 实现进行补充模拟：五个进程最初优先级均为 1，首次选中后分别设为 1～5；前 40 次选择计数为 `4、6、8、10、12`，与短测量的偏差趋势一致。增加到 200 次，计数为 `14、27、40、53、66`，比例更接近目标权重。这能解释启动计费的影响，但不表示只凭主机模拟就已经完整解释了 QEMU 中的全部时间开销。

**处理：** 保持调度器、计算工作量、退出码统计和比例公式不变，将 `priority.c` 的 `MAX_TIME` 从 2000 毫秒延长为 10000 毫秒；默认启动程序也改为 `priority`，便于直接执行 `make qemu`。最终实际运行得到 `sched result: 1 2 3 4 5`。

---

## 五、测试结果与运行分析

### 1. 运行环境与命令

实验在 WSL 中运行，使用 RISC-V GNU 工具链、QEMU、Make 和 Python 3。

在项目目录下执行：

```bash
make clean
make build-priority
make qemu
```

默认用户程序已设为 `priority`，正常构建后也可以直接使用 `make qemu`。程序完成后，按 `Ctrl+A`，再按 `X` 退出模拟器；随后执行：

```bash
make grade
```

在 QEMU 中切换到 RR 的命令如下。

```bash
make clean
make SCHED=rr build-priority
make SCHED=rr qemu
```

### 2. QEMU 实际输出

![扩展版 QEMU 运行 priority 的终端输出](qemu-priority.png)

图 1　默认 Stride 调度下，五个子进程完成计算并退出，内存回收检查通过。

子进程依次以 PID 7、6、4、5、3 的顺序打印结果。父进程按创建顺序调用 `waitpid`，因此按 PID 3 到 7 的顺序输出各自的退出码。下表按优先级排列，以 PID 3 的 624,000 次循环为基准。

| 子进程 PID | 优先级 | 实际 `acc` | 相对优先级 1 的工作量 | 程序取整后的比例 |
| --- | ---: | ---: | ---: | ---: |
| 3 | 1 | 624,000 | 1.000 | 1 |
| 4 | 2 | 1,220,000 | 1.955 | 2 |
| 5 | 3 | 1,784,000 | 2.859 | 3 |
| 6 | 4 | 2,388,000 | 3.827 | 4 |
| 7 | 5 | 2,948,000 | 4.724 | 5 |

程序的比例输出采用原有整数公式：

```c
(status[i] * 2 / status[0] + 1) / 2
```

五个子进程执行相同的计算循环，`acc` 可以近似反映各自获得的 CPU 时间。以优先级 5 为例，2,948,000 ÷ 624,000 ≈ 4.724，经过上式取整后显示为 5。五组原始计数随优先级递增，最终输出为 `sched result: 1 2 3 4 5`。

### 3. 评分与补充检查

![扩展版在 WSL 中执行 make grade 的评分输出](make-grade.png)

图 2　在 `lab6_challenge1/lab6_new` 目录运行 `make grade`，`priority` 用时 10.2 秒，RR、Stride 和输出检查均通过，终端显示 `Total Score: 60/60`。

| 验证项目 | 结果 | 验证范围 |
| --- | --- | --- |
| WSL 下 `make qemu` | 完成运行，比例显示 `1 2 3 4 5` | 实际用户进程、系统调用、时钟和调度链路 |
| 用户进程退出 | `all user-mode processes have quit.` | 子进程退出和父进程回收路径 |
| 退出后内存检查 | `init check memory pass.` | 实现中设置的空闲页、堆保留页及活动分配量检查 |
| 附带 RR 调度测试 | OK | RR 接口与基本队列、时间片行为 |
| 附带 Stride 调度测试 | OK | Stride 接口与基本堆、计费行为 |
| `make grade` | 60/60 | 启动器调整后的原有评分项 |
| RISC-V 对象编译 | 全部生产 C/汇编文件通过 | 包含评分宏启用时的编译检查 |
| 主机补充调度测试 | 通过 | RR 顺序、Stride 边界和长期选择次数 |

主机长期测试在权重预先设为 1～5、持续可运行的条件下，进行 150000 次真实调度器选择，次数分别为 `10000、20000、30000、40000、50000`。另检查零优先级、极大权重、回绕比较和节点移除等边界。它们补充验证数据结构和选择逻辑，不能代替 QEMU 的中断与上下文切换验证。

图 1 和图 2 记录了扩展版在默认配置下的运行与评分。六种策略的对照结果见第八节。

---

## 六、重要知识点及与 OS 原理的对应

| 本实验知识点 | OS 原理对应概念 | 含义、联系与差异 |
| --- | --- | --- |
| `struct sched_class` | 调度机制与策略分离 | 通用入口统一维护调度流程，策略通过函数指针替换；实验接口较小，不等同于完整 Linux 调度子系统 |
| `run_list` 与 `run_link` | 就绪队列 | RR 以专用队列维护候选进程；与记录全部进程的 `proc_list` 用途不同 |
| `time_slice` 与时钟中断 | 时间片轮转和抢占 | 周期中断提供消耗时间片的机会，耗尽后请求重新调度 |
| `need_resched` | 延迟执行的调度请求 | 标记需要调度，由合适的执行路径处理；不能替代进程状态 |
| `wakeup_proc` | 阻塞到就绪的状态转换 | 除修改状态，还必须把进程交回运行队列，否则无法被选中 |
| `lab6_priority` 与步长 | 比例份额调度 | 优先级在此表示正权重，较大值得到较多长期份额；不同于“严格高优先级先运行”的语义 |
| 斜堆最小值选择 | 优先队列与调度开销 | 堆根直接给出最小累计值；插入和删除为摊还对数级，但个别操作不保证最坏对数复杂度 |
| 累计值有符号差比较 | 模运算和有限宽度计数 | 在差值范围约束下支持回绕相对排序，仍需考虑长时间和异常初值的扩展设计 |
| `proc_run`、`switch_to` | 上下文切换 | 调度器决定切换对象，底层切换恢复其执行现场；策略选择和寄存器恢复是不同层次 |
| `local_intr_save/restore` | 单核临界区 | 防止本核中断打断队列更新，不能充当多核共享队列锁 |
| 延长 priority 测量窗口 | 调度公平性的统计观察 | 长期比例不能由极短窗口严格推出，需同时保留原始计数和测试条件 |
| `wait`、退出后内存检查 | 进程生命周期和资源回收 | 多进程调度必须与阻塞、唤醒、退出共同正确，不能只看选择函数的局部结果 |

## 七、OS 原理中重要、但本实验未完整对应的知识点

1. **多核调度与负载均衡。** 本实验只有单核运行队列，没有 CPU 亲和性、跨核迁移、跨核唤醒和全局负载均衡策略。
2. **实时调度。** 未实现 EDF、RM、截止期保障和可调度性分析；获得更多平均份额并不等于满足实时截止时间。
3. **交互式调度和多级反馈队列。** RR、Stride 没有完整区分交互任务和批处理任务，也没有实现动态队列升降级。
4. **优先级反转与继承。** 权重调度不能自动解决低优先级进程持锁导致高优先级进程等待的问题，本次没有优先级继承协议。
5. **CFS 及更完整的公平性机制。** 本次理解了累计计费和比例分配，但没有实现 CFS 的具体队列、权重映射与抢占规则。
6. **完整性能评估。** 本次以相同计算循环和基本自检验证正确性，没有系统测量吞吐量、周转时间、响应时间、尾延迟和切换开销。
7. **通用长期运行的累计值维护。** 对长期休眠后重新入队、极端权重或跨度超出半范围的情况，还需专门设计虚拟时间基准、归一化和更多压力测试。

## 八、Challenge 1：基本调度策略对照实验

在 `kern/schedule/challenge_sched.c` 中实现 FIFO、非抢占式 SJF、抢占式 SJF（SRTF）和非抢占式静态优先级。四种策略共用链表就绪队列，按入队顺序处理相同的选择键。退出、阻塞和主动让出沿用通用调度流程。

| 策略 | 选择方法 | 适用情形与限制 |
| --- | --- | --- |
| FIFO | 从队首取进程，运行期间不按时钟抢占 | 规则简单，队首选择为 O(1)。长作业先到时容易形成护航效应 |
| SJF | 扫描队列，选估计总运行时长最短的进程 | 适合任务时长可估计的批处理。同批短任务能更快完成，持续到来的短任务可能拖延长任务 |
| SRTF | 选择估计剩余时长最短的进程。每个节拍记账，有更短的候选者时请求抢占 | 适合短任务陆续到达的情况。每个节拍最多扫描一次等待队列，估计不准时收益下降 |
| 静态优先级 | 扫描队列，选择数值最高的优先级 | 适合任务重要程度预先已知的场景。持续的高优先级任务可能使低优先级任务长期等待 |
| RR | 使用等长时间片按队列顺序轮转 | 适合强调首次响应和均等执行机会的场景，时间片较短时切换更频繁 |
| Stride | 选择累计值最小者，按权重确定步长 | 适合长期按权重分配 CPU 的场景。短期结果受初始值和时间片粒度影响 |

SJF 和 SRTF 将 `lab6_setpriority(n)` 的参数解释为估计 CPU 节拍数。SRTF 用该估计减去已经运行的节拍，剩余值下限为 1。重新提交估计时，已用节拍从零计。实际剩余时长由进程的执行决定。静态优先级和 Stride 仍将同一参数解释为优先级或权重。

### 对照测试方法

`tests/challenge_bench.c` 直接链接内核中的调度类，每个模拟节拍依次处理到达、上次节拍触发的重新调度和本节拍执行。SRTF 在节拍末请求切换，下一节拍生效。模拟器知道实际运行时长以判定结束，SJF/SRTF 通过进程字段只读取给定的估计值。每组四个任务。

- 同时到达。到达时刻均为 0，实际时长为 18、3、2、1，估计准确。
- 分批到达。到达时刻为 0、2、4、6，实际时长同上，估计准确。
- 估计错误。到达时刻均为 0，实际时长同上，给 SJF/SRTF 的估计为 1、3、2、18。
- 同长任务与空闲。两批分别在 0、12 到达，每批两个任务，实际和估计时长均为 4，权重相同。

前三组的静态优先级和 Stride 权重均为 1、4、2、3。响应时间为首次运行时刻减去到达时刻，周转时间为完成时刻减去到达时刻，等待时间为周转减去实际运行时长。时间均以节拍计。切换次数只计连续忙碌的节拍间由一个任务切到另一个任务，空闲前后不计入。

在 WSL 的实验目录执行以下命令，程序直接调用六种调度类的接口，输出每组任务的平均响应时间、平均等待时间、平均周转时间和切换次数。

```bash
python3 tests/run_host.py --challenge
```

![WSL 主机对照实验的 24 行输出](challenge-results.png)

图 3　四组工作负载下六种调度算法的实测结果。表中时间单位为模拟节拍，最后一列为任务切换次数。

| 用例 | 策略 | 平均响应 | 平均等待 | 平均周转 | 切换次数 |
| --- | --- | ---: | ---: | ---: | ---: |
| 同时到达 | FIFO | 15.50 | 15.50 | 21.50 | 3 |
| 同时到达 | SJF | 2.50 | 2.50 | 8.50 | 3 |
| 同时到达 | SRTF | 2.50 | 2.50 | 8.50 | 3 |
| 同时到达 | 静态优先级 | 3.25 | 3.25 | 9.25 | 3 |
| 同时到达 | RR | 5.75 | 7.25 | 13.25 | 4 |
| 同时到达 | Stride | 2.50 | 2.50 | 8.50 | 3 |
| 分批到达 | FIFO | 12.50 | 12.50 | 18.50 | 3 |
| 分批到达 | SJF | 11.50 | 11.50 | 17.50 | 3 |
| 分批到达 | SRTF | 1.00 | 2.50 | 8.50 | 4 |
| 分批到达 | 静态优先级 | 12.25 | 12.25 | 18.25 | 3 |
| 分批到达 | RR | 4.00 | 5.50 | 11.50 | 5 |
| 分批到达 | Stride | 2.00 | 3.50 | 9.50 | 4 |
| 估计错误 | FIFO | 15.50 | 15.50 | 21.50 | 3 |
| 估计错误 | SJF | 15.25 | 15.25 | 21.25 | 3 |
| 估计错误 | SRTF | 15.25 | 15.25 | 21.25 | 3 |
| 估计错误 | 静态优先级 | 3.25 | 3.25 | 9.25 | 3 |
| 估计错误 | RR | 5.75 | 7.25 | 13.25 | 4 |
| 估计错误 | Stride | 2.50 | 2.50 | 8.50 | 3 |
| 同长任务与空闲 | FIFO | 2.00 | 2.00 | 6.00 | 2 |
| 同长任务与空闲 | SJF | 2.00 | 2.00 | 6.00 | 2 |
| 同长任务与空闲 | SRTF | 2.00 | 2.00 | 6.00 | 2 |
| 同长任务与空闲 | 静态优先级 | 2.00 | 2.00 | 6.00 | 2 |
| 同长任务与空闲 | RR | 2.00 | 2.00 | 6.00 | 2 |
| 同长任务与空闲 | Stride | 2.00 | 2.00 | 6.00 | 2 |

同批任务中，SJF 把平均等待由 FIFO 的 15.50 降至 2.50 节拍，且两者都只切换 3 次。分批到达时，非抢占式 SJF 要等先到的长任务运行完。SRTF 在更短任务进入队列后抢占，把平均响应降至 1.00 节拍，切换 4 次。估计错误时，SJF 和 SRTF 都先执行被低估的长任务，平均等待回到 15.25 节拍。同长用例确认了空闲段与同键排序的处理。

图 3 中的 24 行结果与 `tests/challenge-results.csv` 一致。分批到达时，SRTF 比 FIFO 多切换 1 次，平均等待时间从 12.50 降到 2.50 节拍，减少了 80%。这组测试按节拍统计各进程的执行情况，未计入切换寄存器和页表的实际耗时。

四种新增策略已通过 RISC-V 对象编译和主机对照测试。若要在 QEMU 中单独运行某个策略，可先执行 `make clean`，再执行 `make SCHED=srtf qemu`，将 `srtf` 替换为 `fifo`、`sjf` 或 `priority` 即可切换。

## 参考资料

- [课程 Lab 6 练习与模块要求](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_2_1_exercises.html)
- [课程标准提示词结构](http://oslab.mobisys.top/lab2026/_book/lab0.5/3_prompt_structure.html)
- [RR 调度算法实现](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_3_4_RR.html)
- [使用优先队列实现 Stride Scheduling](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_3_5_2_priority_queue.html)
- [Lab 6 实验报告要求](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_5_labs_requirement.html)
- [小组仓库 OS-102](https://github.com/Msynku/OS-102)
