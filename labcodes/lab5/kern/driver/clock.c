// 文件导读：时钟初始化与下一次定时事件。init.c 调用 clock_init，
// trap.c 的时钟中断处理调用 clock_set_next_event 并更新 ticks、请求调度。
#include <clock.h>
#include <defs.h>
#include <sbi.h>
#include <stdio.h>
#include <riscv.h>

volatile size_t ticks;

// 读取硬件 time 计数；RV32 分高低两次读并重试，避免低半部溢出造成不一致。
static inline uint64_t get_cycles(void) {
#if __riscv_xlen == 64
    uint64_t n;
    __asm__ __volatile__("rdtime %0" : "=r"(n));
    return n;
#else
    uint32_t lo, hi, tmp;
    __asm__ __volatile__(
        "1:\n"
        "rdtimeh %0\n"
        "rdtime %1\n"
        "rdtimeh %2\n"
        "bne %0, %2, 1b"
        : "=&r"(hi), "=&r"(lo), "=&r"(tmp));
    return ((uint64_t)hi << 32) | lo;
#endif
}

static uint64_t timebase;

/* *
 * clock_init - initialize 8253 clock to interrupt 100 times per second,
 * and then enable IRQ_TIMER.
 * */
// 按本实验 QEMU 假定的 10MHz 时基设置每秒约 100 次中断，启动首个事件并使能。
void clock_init(void) {
    // divided by 500 when using Spike(2MHz)
    // divided by 100 when using QEMU(10MHz)
    timebase = 1e7 / 100;
    clock_set_next_event();
    set_csr(sie, MIP_STIP);

    // initialize time counter 'ticks' to zero
    ticks = 0;

    cprintf("++ setup timer interrupts\n");
}

// 每次以当前时钟值加间隔设置下一事件，SBI 负责向固件发出定时请求。
void clock_set_next_event(void) { sbi_set_timer(get_cycles() + timebase); }
