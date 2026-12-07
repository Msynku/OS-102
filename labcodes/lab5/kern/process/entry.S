// 文件导读：新内核线程第一次恢复执行时的入口；由 proc.c 的 kernel_thread
// 构造现场指向这里。s0 保存 fn，s1 保存 arg，函数返回值交给 do_exit。
.text
.globl kernel_thread_entry
kernel_thread_entry:        # void kernel_thread(void)
    // ===== 1. 把参数传给线程函数并调用它 =====
	move a0, s1
	jalr s0

	// ===== 2. 函数返回后用 a0 中的结果退出线程 =====
	jal do_exit
