# Lab 5 用户程序实验报告

实验日期：2026-12-01；最近一次课程评分：2026-12-04。

## 小组成员

沿用 Lab 4 的三位成员。下面按本次任务及上次实验的学习内容分配代码复核、测试和答辩责任；代码由 Codex 根据用户请求和课程手册辅助完成，分工本身不代表成员此前已独立编写对应代码。

| 姓名 | 学号 | Lab 5 分工 |
| --- | --- | --- |
| 唐源 | 2411938 | 模块三：`do_fork`、`copy_mm`、`dup_mmap`、`copy_range`；复核父子地址空间、页表和进程复制测试。 |
| 马诗渊 | 2413905 | 模块二：第一个用户进程的创建、装载与等待，包括 `alloc_proc`、`kernel_thread`、`copy_thread`、`init_main`、`user_main`、`kernel_execve`、`do_execve`、`load_icode`、`do_wait`。 |
| 颜国庄 | 2413140 | 模块一与模块四：系统调用和 Trap 接入、`do_exit`、`do_yield`、`do_kill`；复核 `RESTORE_ALL` 及系统调用调试。 |

代码中的 `lab5 function...` 注释按上表标注负责人学号和姓名，便于对应复核责任。`do_wait` 归模块二，`sys_wait` 归模块一，退出与等待需要两位负责人一起核对。各成员分别准备所属模块的提示词、测试和报告内容，整体调用链由三人共同准备。

## 一、实验目标和整体逻辑

本实验将前几次实验中的物理内存、页表、Trap、内核线程及调度机制组合起来，使用户程序能在 U 态运行，通过系统调用请求内核服务，创建子进程并在退出后被回收。主要执行链如下：

```text
kern_init → 物理/虚拟内存初始化 → proc_init → idleproc / initproc
→ init_main → user_main → kernel_execve → do_execve → load_icode
→ 构造用户 Trap 帧 → __trapret → sret → 用户程序
→ ecall → __alltraps → trap → syscall → do_* → sret → 用户程序
→ exit → do_exit → 父进程 do_wait → 回收子进程
```

用户程序先单独编译为 ELF，再被包装成可链接对象并包含在内核镜像中。系统启动时，这些 ELF 字节随内核镜像进入内存；运行目标程序时，`load_icode` 再解析 ELF，把各段复制到新用户地址空间。这与常见通用操作系统从文件系统读取可执行文件不同，因为本实验阶段没有完整的文件系统加载流程。

## 二、前置代码及特权级切换

恢复了 Lab 2 的 First Fit 物理页分配、页表映射，Lab 3 的异常入口和时钟中断，以及 Lab 4 的上下文切换和轮转调度。`proc_struct` 在此前结构上增加退出码、等待状态和父子/兄弟关系。

`SAVE_ALL` 使用 `sscratch` 区分来自用户态或内核态的 Trap。返回用户态前，`RESTORE_ALL` 根据保存的 `sstatus.SPP` 把内核栈顶放入 `sscratch`，恢复 `sepc`、`sstatus` 和通用寄存器，最后由 `sret` 恢复用户态。内核态 Trap 保持 `sscratch == 0` 的约定。时钟中断设置 `need_resched`，以便运行中的用户进程被抢占。

## 三、四个模块的 spec、提示词与实现

课程 [标准提示词结构](http://oslab.mobisys.top/lab2026/_book/lab0.5/3_prompt_structure.html)要求以 `[PROMPT]`、`[RELY]`、`[GUARANTEE]`、`[SPECIFICATION]` 四部分描述一个功能模块，其中主要函数需要有前置条件和后置条件，复杂路径可补充分支和约束。

本次用户先后提出“根据指导手册,以及源码看看该实验如何完成；手册还是那个网站”和“完成该实验”；AI 根据手册和源码实现并调试。以下四份是**事后结合当前工程重构的可复用提示词**，用于说明需求与接口，并非声称四份提示词曾作为原文逐条输入，也不代表负责人已经实际完成相应操作。如果需要提交真实交互记录，应以实际对话为准。

### 模块一：用户态系统调用

**Spec：** 用户通过 `ecall` 进入内核；`a0` 是调用号，`a1`～`a5` 是参数，结果回到 `a0`。非法调用号返回 `-E_INVAL`，用户态 `ecall` 的 `epc` 前移 4 字节，指针参数需检查合法范围。

**四段式提示词（重构示例）：**

```text
[PROMPT]
任务：完成用户态系统调用的异常入口、分发与内核转接，涉及
kern/trap/trap.c、kern/syscall/syscall.c；与 user/libs/syscall.c 对接。
操作要求：在工程的对应实现位置修改实际文件，保留函数签名和已有接口；
不要为通过测试而改测试程序。输出修改说明、构建和测试结果。

[RELY]
- user/libs/syscall.c 和 libs/unistd.h 定义本工程的调用约定与编号：
  a0 传调用号，a1～a5 传参数，返回值写入 a0。
- current->tf 指向当前 Trap 现场；tf->cause 区分异常，tf->epc 为返回地址；
  CAUSE_USER_ECALL 表示用户态 ecall。
- 可用内核入口包括 do_exit、do_fork、do_wait、do_execve、do_yield、do_kill、
  cputchar、print_pgdir；用户指针应由具体处理路径结合地址空间检查。

[GUARANTEE]
必须实现或更新以下接口，签名与工程声明一致：
void exception_handler(struct trapframe *tf);
void syscall(void);
static int sys_exit(uint64_t arg[]);
static int sys_fork(uint64_t arg[]);
static int sys_wait(uint64_t arg[]);
static int sys_exec(uint64_t arg[]);
static int sys_yield(uint64_t arg[]);
static int sys_kill(uint64_t arg[]);
static int sys_getpid(uint64_t arg[]);
static int sys_putc(uint64_t arg[]);
static int sys_pgdir(uint64_t arg[]);
可以增加模块内部 static 辅助函数，但不得改变公开接口。

[SPECIFICATION]
## exception_handler
Pre-Condition：tf 是本次同步异常的有效保存现场。
Post-Condition：用户 ecall 的返回地址前移 4，并进入系统调用分发；
其他未处理异常按用户态退出、内核态 panic 的现有策略处理。
Case：不可将所有异常都当作 ecall，也不能让同一 ecall 反复执行。

## syscall
Pre-Condition：current 和 current->tf 有效，现场中保存编号和参数。
Post-Condition：有效编号调用对应处理函数，返回值写回保存的 a0。
Case：编号越界或没有处理函数时返回 -E_INVAL，不越界访问分发表。

## sys_exit
Pre-Condition：arg[0] 为退出码。
Post-Condition：交由 do_exit 结束当前进程；正常退出路径不返回原用户程序。
## sys_fork
Pre-Condition：当前用户进程的栈指针和 Trap 现场有效。
Post-Condition：调用 do_fork；父进程获得子 PID，子进程恢复后得到 0。
## sys_wait
Pre-Condition：arg[0] 是 PID，arg[1] 是可为 NULL 的退出码地址。
Post-Condition：把等待请求和状态地址交给 do_wait，返回其结果。
## sys_exec
Pre-Condition：参数依次为名称、名称长度、ELF 地址和映像大小。
Post-Condition：交给 do_execve；成功后恢复到新程序入口，失败返回或退出按实现处理。
## sys_yield
Pre-Condition：当前进程可以发起让出请求。
Post-Condition：调用 do_yield 并返回其状态。
## sys_kill
Pre-Condition：arg[0] 是目标 PID。
Post-Condition：调用 do_kill，向用户返回处理结果。
## sys_getpid
Pre-Condition：current 有效。
Post-Condition：返回当前进程的 PID。
## sys_putc
Pre-Condition：arg[0] 包含待输出字符。
Post-Condition：调用内核控制台输出接口并返回状态。
## sys_pgdir
Pre-Condition：页表打印接口可用。
Post-Condition：调用 print_pgdir 打印当前适用的页表信息并返回状态。

Requirements：保持用户态与内核态参数约定一致；不要直接信任用户指针；
进程退出或切换程序后不得假定会回到原用户指令。
```

**实现：** `kern/trap/trap.c` 将用户态 `ecall` 转交给 `kern/syscall/syscall.c`；后者分发 `exit`、`fork`、`wait`、`exec`、`yield`、`kill`、`getpid`、`putc` 和页表查看。用户态封装使用固定数量的机器字参数和显式寄存器变量，避免原代码从未传入的变参读取数据以及用 `sd` 写入 4 字节 `int` 局部变量。

### 模块二：创建并加载第一个用户进程

**Spec：** `proc_init` 创建 `idleproc` 和 `initproc`，由 `init_main` 创建 `user_main`；加载 ELF 时建立地址空间、程序段和用户栈，并从用户入口运行；父进程等待并回收子进程。

**四段式提示词（重构示例）：**

```text
[PROMPT]
任务：在 kern/process/proc.c 中完成第一个用户程序的创建、装载和等待。
操作要求：修改工程实际文件，保留已有结构和公开签名；复用现有内存、调度
和 Trap 返回接口，不修改测试样例。输出修改说明和验证结果。

[RELY]
- proc_struct、context 和 trapframe 的实际字段分别见 kern/process/proc.h
  与 kern/trap/trap.h；current 是当前进程，idleproc 与 initproc 是特殊进程。
- 内核程序映像经 KERNEL_EXECVE / KERNEL_EXECVE2 取得名称、二进制起始地址和大小；
  普通构建启动 hello，测试构建可由 TEST、TESTSTART、TESTSIZE 选择程序。
- 可用接口包括 alloc_proc、setup_kstack、do_fork、copy_thread、find_proc、
  mm_create、setup_pgdir、mm_map、pgdir_alloc_page、exit_mmap、put_pgdir、
  mm_destroy、copy_from_user、user_mem_check、forkrets 和 schedule。
- ELF 头和程序头定义见 libs/elf.h；用户栈布局和权限定义见 memlayout.h、mmu.h。

[GUARANTEE]
必须实现或更新以下手册接口：
static int init_main(void *arg);
static struct proc_struct *alloc_proc(void);
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
int do_wait(int pid, int *code_store);
static int user_main(void *arg);
static int kernel_execve(const char *name, unsigned char *binary, size_t size);
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
static int load_icode(unsigned char *binary, size_t size);
关联辅助函数 copy_thread 也需与新线程的首次运行现场保持一致；
允许按需增加本模块 static 辅助函数，不改变已有公开接口。

[SPECIFICATION]
## alloc_proc
Pre-Condition：内核堆分配器已初始化。
Post-Condition：成功返回已初始化的进程控制块；失败返回 NULL。
Case：初始状态为 PROC_UNINIT、PID 尚未分配，初始页目录采用启动页表。

## kernel_thread
Pre-Condition：fn 是有效的内核线程入口，arg 为其参数。
Post-Condition：准备可在内核态启动 fn(arg) 的现场，交 do_fork 创建，
成功返回新 PID，失败传递错误；创建成功不等于线程立即运行。

## copy_thread（关联辅助函数）
Pre-Condition：目标 PCB 和其内核栈已分配，tf 是调用者提供的有效现场。
Post-Condition：在子内核栈准备现场和首次切换上下文；子现场 a0 为 0，
栈指针按 stack 参数和现有内核线程路径设置。

## init_main
Pre-Condition：initproc 已由进程初始化流程创建并被调度运行。
Post-Condition：创建 user_main，等待并回收其后续子进程；当前实现还检查资源
回收状态，然后睡眠并让出 CPU。
Case：创建失败时沿现有内核错误处理路径报告。

## do_wait
Pre-Condition：pid 为调用方给出的进程编号，code_store 为 NULL 或待检查的地址。
Post-Condition：目标子进程退出后回传退出码、解除进程关系并释放剩余内核资源。
Case 1：pid=0 等待任意子进程；pid>0 等待指定的直接子进程。
Case 2：目标尚未退出则睡眠，唤醒后重新检查；无匹配子进程返回错误。
Case 3：pid<0 或用户地址不合法时返回错误；等待期间收到退出请求按现有退出路径处理。

## user_main
Pre-Condition：该过渡线程已被调度，构建提供所选内嵌 ELF 的符号。
Post-Condition：选择测试程序或默认 hello，交 kernel_execve 启动。

## kernel_execve
Pre-Condition：name、binary、size 指向待启动的内嵌程序信息。
Post-Condition：调用 do_execve；成功后经现有 Trap 返回路径进入用户态，
不继续执行原内核线程调用位置；失败遵循现有错误处理路径。

## do_execve
Pre-Condition：当前进程及其 Trap 现场有效，参数描述待装载的 ELF。
Post-Condition：当前进程替换为新程序映像，进程身份不因 exec 新建。
Case 1：用户态传入的名称和映像在旧地址空间撤销前检查并按需暂存。
Case 2：按 mm 引用计数释放旧地址空间；调用 load_icode 建立新环境。
Case 3：参数错误返回错误；装载失败按当前 do_exit 路径结束进程。

## load_icode
Pre-Condition：binary/size 指定可访问的 ELF 字节，当前进程现场可更新。
Post-Condition：检查 ELF、建立用户 mm/页表、代码和数据段及用户栈，
设置用户入口、栈顶和返回状态；成功返回 0，失败返回错误并清理部分资源。
Case：段的文件大小不超过内存大小，未初始化的内存部分清零；用户栈最低页
保留为保护页，不分配普通栈页面。

Requirements：地址和文件偏移边界检查必须先于复制；旧 mm 不再使用时才回收；
设置好现场后仍需通过 sret 返回路径真正进入用户态。
```

**实现：** `alloc_proc` 清零 PCB 并设置初始状态；`load_icode` 创建 `mm` 和页表，按 ELF `PT_LOAD` 分配页面、复制文件内容并清零未初始化部分，再设置用户栈、入口和状态寄存器。`kernel_execve` 通过 `forkrets` 复用 `__trapret`，使第一个程序真正进入 U 态。新增用户库 `exec` 封装并在旧用户地址空间失效前复制用户提供的 ELF 映像。

### 模块三：复制用户进程

**Spec：** 普通 `fork` 为子进程建立独立 PCB、内核栈、Trap 帧和用户页面；父进程得到子 PID，子进程返回 0；共享地址空间路径维护引用计数，分配失败时回收已分配资源。

**四段式提示词（重构示例）：**

```text
[PROMPT]
任务：完成普通用户 fork 的进程创建和地址空间复制；修改
kern/process/proc.c、kern/mm/vmm.c、kern/mm/pmm.c 中对应实现。
操作要求：在工程实际文件中工作，保留声明及已有 Lab 5 标记，不改测试样例；
区分普通用户 fork、共享地址空间和无用户 mm 的内核线程路径。
输出要求：报告修改点，运行已有进程和内存隔离测试并如实记录结果。

[RELY]
- proc_struct、trapframe、mm_struct、vma_struct 定义和字段以工程头文件为准；
  current 表示当前进程，CLONE_VM 见 libs/unistd.h。
- 可用 alloc_proc、setup_kstack、copy_thread、get_pid、hash_proc、set_links、
  wakeup_proc、mm_create、setup_pgdir、lock_mm/unlock_mm、vma_create、
  insert_vma_struct、get_pte、pte2page、alloc_page、page2kva、page_insert。
- Page 大小是 PGSIZE；映射权限包括 PTE_U、PTE_R、PTE_W、PTE_X；
  失败回滚可借助 exit_mmap、put_pgdir、mm_destroy 和 put_kstack。

[GUARANTEE]
必须实现或更新：
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
可使用或补充模块内部 static 辅助函数，不改变上述接口。

[SPECIFICATION]
## do_fork
Pre-Condition：current 和传入的初始现场有效，内核进程管理结构已初始化。
Post-Condition：建立子 PCB、内核栈、内存和执行现场，登记 PID/父子关系并
使子进程可运行；父进程路径返回子 PID，子进程恢复后看到返回值 0。
Case：达到进程上限或资源不足时返回错误并释放已取得的资源，不发布半成品进程。
Requirements：PID 和进程关系的登记使用工程现有的本地中断保护；调度时序
不能假定子进程一定先于或后于父进程执行。

## copy_mm
Pre-Condition：proc 是已分配的子 PCB，clone_flags 指明地址空间选项。
Post-Condition：普通 fork 创建独立 mm 和页表并复制区域，成功返回 0。
Case 1：父进程没有用户 mm 时不复制用户空间。
Case 2：设置 CLONE_VM 时共享已有 mm，并维护 mm 引用计数。
Case 3：分配或复制失败时清理本函数建立的部分资源并返回错误。

## dup_mmap
Pre-Condition：from 是父 mm，to 是已创建页表的目标 mm。
Post-Condition：逐个复制 VMA 的范围及权限，并调用页面复制接口处理实际映射。
Case：途中失败时返回错误，调用方负责清理已建立的目标地址空间。

## copy_range
Pre-Condition：源、目标页表有效，[start,end) 为页对齐的合法用户范围。
Post-Condition：复制范围内有效页的映射和访问权限，成功返回 0。
Case 1：share=false 时分配目标页面并复制内容；未建立的页表或无效页跳过。
Case 2：share=true 时目标映射使用同一物理页，并由映射接口维护引用计数。
Case 3：分配或映射失败时返回错误；本次尚未映射的新页须释放，
已建立的部分映射由上层回滚。

Requirements：普通 fork 调用的复制路径不得让父子对各自页面的写入互相影响；
页面引用计数和 TLB 刷新应遵守工程现有的 page_insert/page_remove 约定。
```

**实现：** `do_fork` 分配 PCB 和内核栈，调用 `copy_mm`、`copy_thread`，在临界区分配 PID 并加入哈希表和进程树，最后唤醒子进程。普通 `fork` 逐页复制，`CLONE_VM` 共用 `mm` 并增加引用计数。`forkisolation` 测试验证父子写入隔离和退出码。

### 模块四：退出、等待、让出和终止

**Spec：** 退出进程释放用户地址空间，成为僵尸并唤醒等待它的父进程；父进程完成 PCB、内核栈和关系链表的最终回收。`yield` 请求调度，`kill` 标记目标并唤醒可中断等待。

**四段式提示词（重构示例）：**

```text
[PROMPT]
任务：完成 kern/process/proc.c 中的退出、主动让出和终止请求处理。
操作要求：修改工程实际文件，保留既有函数签名和进程关系结构；
与模块二 do_wait、模块一系统调用入口保持一致，不修改测试程序。
输出要求：说明状态转换、资源由谁回收，并记录运行结果。

[RELY]
- proc_struct 的 state、exit_code、parent、cptr、optr、yptr、wait_state、flags
  及 need_resched 字段见 kern/process/proc.h。
- PROC_ZOMBIE、WT_CHILD、WT_INTERRUPTED、PF_EXITING、idleproc、initproc
  及 current 的含义以工程定义为准。
- 可用 mm_count_dec、exit_mmap、put_pgdir、mm_destroy、find_proc、
  wakeup_proc、schedule、local_intr_save/local_intr_restore 等接口。
- 父进程在 do_wait 中读取退出码并完成子进程内核栈和控制块的回收。

[GUARANTEE]
必须实现或更新：
int do_exit(int error_code);
int do_yield(void);
int do_kill(int pid);
可根据需要增加 static 辅助函数，但不改变上述接口及已有状态字段约定。

[SPECIFICATION]
## do_exit
Pre-Condition：当前进程允许退出，error_code 为需要保存的退出码。
Post-Condition：切离旧用户地址空间，按引用计数处理不再使用的 mm；
保存退出码并进入 PROC_ZOMBIE，必要时唤醒父进程，最后调度其他进程。
Case 1：当前进程还有子进程时，将其转交 initproc；必要时唤醒相应等待者。
Case 2：idleproc 和 initproc 不得走普通退出路径。
Requirements：不能释放当前正在使用的内核栈；剩余 PCB 和栈由父进程 do_wait
回收。更新退出状态与父子关系时使用工程的临界区约定。

## do_yield
Pre-Condition：current 指向当前可执行进程。
Post-Condition：设置重新调度标记并返回 0；实际由返回路径中的调度器选择进程。
Requirements：不承诺某个指定进程立即运行。

## do_kill
Pre-Condition：pid 指明目标进程。
Post-Condition：合法目标设置 PF_EXITING；如目标处于可中断等待则唤醒，返回 0。
Case：目标不存在、为受保护的 initproc 或已标记退出时返回 -E_INVAL。
Requirements：此函数发出退出意图，不在此直接释放目标的全部资源；
目标在相应检查点进入 do_exit。
```

**实现：** `do_exit` 切回内核页表，按引用计数回收用户空间，将子进程交给 `initproc`，再变为僵尸并调度出去；`do_wait` 处理等待、唤醒和最终释放。`idleproc`、`initproc` 不允许普通退出。`waitkill` 和 `forktree` 分别验证等待时被终止、孤儿移交及进程树回收。

## 四、实际遇到的问题与解决过程

1. **新工具链默认架构不匹配。** 首次编译出现 RV64 指令和 CSR 不被识别。明确指定 `-march=rv64gc -mabi=lp64` 后，编译器生成 RV64 对象。
2. **新版链接器不能混合原有的 ELF 和 `--format=binary` 链接方式。** 将用户 ELF 先用 `objcopy -I binary -O elf64-littleriscv` 包装成 RISC-V 对象，再与内核对象链接；原来的 `_binary_obj___user_*` 符号仍可供加载器使用。
3. **内核最初停在 OpenSBI 后。** 检查启动汇编发现，启用 `satp` 后 CPU 还要在低地址执行几条指令，而初始页表没有对应恒等映射。参考前次实验，在根表中增加启动期间的低地址映射后，内核成功进入 `kern_init`。
4. **非叶子页表项权限不符合 Sv39。** 原框架为目录项设置 `PTE_U`，此前 Lab 4 已遇到新版 QEMU 的页表遍历失败。目录项改为 `ptd_create`，相应自检也改为检查非叶子项的 U/A/D 位为 0；叶子项仍按用户页面所需权限设置。
5. **完整评分首次卡住。** 评分脚本先构建普通内核，再以 `DEBUG_GRADE` 运行测试，但构建目标只触碰 `proc.c`，导致 `trap.c` 没有以测试宏重编译，计时结束路径不生效。将 `trap.c` 加入测试目标重编译列表后，评分可以正常结束。
6. **除零测试的 C 表达式被优化。** `1 / zero` 在 C 中属于未定义行为，新 GCC 在 `-O2` 下将测试化简，实际打印 0。测试改为直接执行 RISC-V `divw`，保留原先验证硬件除零结果为 -1 的目的，评分期望没有改变。
7. **检查资源回收时发现框架的目录页释放判断存在风险。** 原 `exit_range` 未对整张下级表是否为空作可靠判断。修正为检查完整页表和目录后再释放；`init_main` 结合空闲页、SLOB 保留页和活动堆分配量执行回收检查。
8. **大块堆分配的取整边界。** 原 `find_order` 通过右移请求大小计算阶数，在某些非 2 的幂边界可能少分配一页。改为逐级比较实际容量，并用用户态 `exec` 加载真实 ELF 的测试覆盖大块临时分配与释放。

## 五、测试结果

本机环境：Windows、xPack RISC-V GCC 15.2.0、QEMU 11.0.0、GNU Make 4.4.1、Python 3.11。2026-12-04 的课程评分日志见 `validation/grade-2026-12-04.log`，`validation/grade.log` 是此前保存的历史记录；补充测试日志也在 `validation/`。

| 测试 | 验证内容 | 结果 |
| --- | --- | --- |
| `make grade` | 13 个用户程序及进程创建、系统调用、进程控制等注入检查 | 130/130（2026-12-04） |
| `forkisolation` | 父子页面独立、`waitpid` 返回退出码 | PASS |
| `forktree` | 31 个分支、孤儿移交与回收 | PASS |
| `waitkill` | 等待中的进程被终止、其子进程回收 | PASS |
| `exectest` | 用户地址空间提供真实 ELF，经 `exec` 替换映像并运行 `hello` | PASS |

2026-12-04 在当前源码的隔离副本中重新运行 `make grade`，全部 13 项检查通过，总分 130/130。为解决沙箱对本地调试连接的限制，评分时临时使用 QEMU 启动包装器，将 GDB 监听地址限制为 `127.0.0.1:1234`；本次没有修改评分脚本、测试内容或工程的构建配置。

**评分依据：**相对用户提供的原始 `lab5.zip`，当前工程在此前实现阶段已将 `tools/grade.sh` 的 QEMU 启动方式从 `-device loader` 调整为 `-kernel`，评分检查项和分值未改；`user/divzero.c` 也曾将 C 的除零表达式改为直接执行 RISC-V `divw`，以在当前编译器优化下检查指令结果。`Makefile` 的工具链和构建适配见第四节。因此，本次 130/130 是基于这些**已有适配**的当前工程所得，不应称为完全未修改原始测试环境的评分。

2026-12-03 的隔离补充测试曾有一轮四项通过；`forktree` 多次运行中有偶发输出匹配失败，一次失败日志可见不同进程的字符输出交错，脚本因此没有识别出全部连续分支字符串。该次运行仍输出用户进程全部退出及内存检查完成，不能据此宣称该输出检查始终稳定。

例如，在准备好 Make、RISC-V 工具链和 QEMU 的 shell 中，可运行：

```sh
make grade GCCPREFIX=riscv-none-elf-
python3 tools/validate_extra.py --gccprefix riscv-none-elf-
python3 tools/trace_ecall.py --gccprefix riscv-none-elf-
```

本机使用的 QEMU 位于 `E:/OS/.lab3-check/qemu/qemu-system-riscv64.exe`；若不在 `PATH`，后两个脚本可用 `--qemu` 指定。评分脚本使用临时目录并清理构建输出。

## 六、系统调用调试与 QEMU 源码

已使用 RISC-V GDB 实际跟踪 `hello` 的 `getpid` 调用，完整记录在 `validation/ecall-sret-gdb.log`。这次构建中的观察值如下，地址会随重新编译改变：

| 位置 | 实际观察 |
| --- | --- |
| 用户态 `ecall` 前 | `pc = 0x800092`，`a0 = 18`（`SYS_getpid`） |
| 进入 `__alltraps` | `scause = 8`，`sepc = 0x800092`，`sscratch` 指向内核栈 |
| `sret` 前 | `sepc = 0x800096`，`a0 = 2` |
| `sret` 后 | 返回用户地址 `0x800096`，`a0` 仍为进程号 2 |

`validation/qemu-tcg.log` 是实际运行 QEMU 时通过 `-d in_asm,int` 记录的翻译块和异常日志，其中可看到用户地址上的 `ecall`、`riscv_cpu_do_interrupt` 报告的 `user_ecall`、以及 `sret` 指令。结合 QEMU 11.0.0 发行版源码阅读：`trans_ecall` 生成异常，`riscv_cpu_do_interrupt` 根据当前特权级和委托规则处理 Trap；`trans_sret` 生成 `helper_sret` 调用，后者根据 `SPP`、`SPIE` 和 `sepc` 恢复目标状态。TCG 将客户机指令翻译为宿主机可执行的翻译块；同一个块可能被缓存并重复执行，因此“翻译时断点”和“每次执行断点”并不总是同一时刻。

**完成范围：** 已实际完成客户机侧 GDB 单步、QEMU 自身的翻译/异常日志观察和源码阅读。本机 QEMU 可执行文件没有调试符号，尚未使用第二个宿主机 GDB 在 QEMU C 函数中单步。若课程要求严格完成双重 GDB 分支任务，应使用带调试符号的 QEMU 构建，按课程手册继续在 `trans_ecall`、`riscv_cpu_do_interrupt`、`helper_sret` 等位置跟踪；不要将本次日志冒充为宿主机 GDB 单步结果。

## 七、知识点与 OS 原理的联系

| 实验知识点 | OS 原理中的对应概念 | 联系与差异 |
| --- | --- | --- |
| `ecall`、Trap 帧、`sret` | 系统调用与特权级切换 | 通过受控入口进入内核；本实验使用 RISC-V 寄存器和特权级实现 |
| `mm_struct`、VMA、Sv39 页表 | 虚拟地址空间与分页 | VMA 描述合法区间，页表实现虚实映射和访问权限 |
| PCB、`switch_to`、`schedule` | 进程控制块和上下文切换 | PCB 管理进程状态，切换时恢复内核执行上下文 |
| `fork`、`exec`、`wait`、`exit` | 进程创建、程序替换与回收 | `fork` 复制，`exec` 替换程序映像，父进程完成最终回收 |
| 页引用计数及 TLB 刷新 | 共享资源和地址翻译缓存一致性 | 页在最后一个映射消失后释放；页表变化后刷新缓存 |

OS 原理中重要但本次没有完整实现的内容包括按需分页与换页、多核同步与调度、信号、完整文件系统和权限模型。COW 是手册中的额外 Challenge；本次普通 `fork` 使用逐页复制，未实现 COW。

## 参考资料

- [课程 Lab 5 练习](http://oslab.mobisys.top/lab2026/_book/lab5/lab5_2_1_exercises.html)
- [课程 GDB 系统调用分支任务](http://oslab.mobisys.top/lab2026/_book/lab5/lab5_4_gdb_ecall.html)
- [课程报告要求](http://oslab.mobisys.top/lab2026/_book/lab5/lab5_5_lab_requirement.html)
- [QEMU 11.0.0 RISC-V 特权指令翻译](https://github.com/qemu/qemu/blob/v11.0.0/target/riscv/insn_trans/trans_privileged.c.inc)
- [QEMU 11.0.0 异常处理](https://github.com/qemu/qemu/blob/v11.0.0/target/riscv/cpu_helper.c)
- [QEMU 11.0.0 `sret` 帮助函数](https://github.com/qemu/qemu/blob/v11.0.0/target/riscv/op_helper.c)
- [QEMU TCG 翻译器说明](https://www.qemu.org/docs/master/devel/tcg.html)
