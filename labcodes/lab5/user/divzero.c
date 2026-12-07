#include <stdio.h>
#include <ulib.h>

int zero;

int
main(void) {
    // C division by zero is undefined; issue the RISC-V instruction directly
    // so this test checks the architectural result even under optimization.
    int value;
    asm volatile ("divw %0, %1, %2" : "=r"(value) : "r"(1), "r"(zero));
    cprintf("value is %d.\n", value);
    panic("FAIL: T.T\n");
}

