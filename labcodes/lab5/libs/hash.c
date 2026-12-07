// 文件导读：32 位整数散列；proc.c 用它将 PID 映射到进程哈希桶，再比较 PID。
// 散列只缩小查找范围，桶内仍可能有碰撞，find_proc 必须继续逐项比较。
#include <stdlib.h>

/* 2^31 + 2^29 - 2^25 + 2^22 - 2^19 - 2^16 + 1 */
#define GOLDEN_RATIO_PRIME_32       0x9e370001UL

/* *
 * hash32 - generate a hash value in the range [0, 2^@bits - 1]
 * @val:    the input value
 * @bits:   the number of bits in a return value
 *
 * High bits are more random, so we use them.
 * */
// val 乘固定常量后取高 bits 位，结果范围为 [0,2^bits)；调用者须提供合理位数。
// 例：进程表使用 10 位散列结果，作为 1024 个桶中的下标。
uint32_t
hash32(uint32_t val, unsigned int bits) {
    uint32_t hash = val * GOLDEN_RATIO_PRIME_32;
    return (hash >> (32 - bits));
}

