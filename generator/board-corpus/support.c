
#include <stdint.h>
uint32_t adjust(uint32_t n) {
    n = (n ^ (n >> 16)) * 0x7feb352du;
    return n ^ (n >> 15);
}
