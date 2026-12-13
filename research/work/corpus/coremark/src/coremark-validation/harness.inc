#include "coremark.h"

enum { data_bytes = COREMARK_DATA_BYTES, iterations = 32 };
_Alignas(4) static ee_u8 memory[data_bytes];
static core_results result;
static volatile ee_s16 input_seed = COREMARK_SEED;

void initialise_benchmark(void) {
    result.seed1 = input_seed;
    result.seed2 = input_seed;
    result.seed3 = COREMARK_STEP;
    result.size = sizeof(memory) / NUM_ALGORITHMS;
    result.iterations = iterations;
    result.execs = ALL_ALGORITHMS_MASK;
    result.memblock[0] = memory;
    for (unsigned i = 0; i < NUM_ALGORITHMS; i++)
        result.memblock[i + 1] = memory + i * result.size;
    result.list = core_list_init(result.size, result.memblock[1], result.seed1);
    core_init_matrix(result.size, result.memblock[2],
                     (ee_s32)((ee_u16)result.seed1 | ((ee_u32)(ee_u16)result.seed2 << 16)),
                     &result.mat);
    core_init_state(result.size, result.seed1, result.memblock[3]);
}

void warm_caches(int count) {
    (void)count;
}

int benchmark(void) {
    iterate(&result);
    return result.crc;
}

int verify_benchmark(int crc) {
    return (ee_u16)crc == COREMARK_FINAL_CRC &&
           result.crclist == COREMARK_LIST_CRC &&
           result.crcmatrix == COREMARK_MATRIX_CRC &&
           result.crcstate == COREMARK_STATE_CRC;
}

#ifdef COREMARK_HOST_REFERENCE
#include <stdio.h>

int main(void) {
    initialise_benchmark();
    int crc = benchmark();
    printf("%04x %04x %04x %04x\n", (unsigned)(ee_u16)crc,
           (unsigned)result.crclist, (unsigned)result.crcmatrix,
           (unsigned)result.crcstate);
    return verify_benchmark(crc) ? 0 : 1;
}
#endif
