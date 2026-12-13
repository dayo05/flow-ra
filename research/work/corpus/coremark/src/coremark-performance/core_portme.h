#ifndef FLOW_CORE_PORTME_H
#define FLOW_CORE_PORTME_H

#include <stddef.h>
#include <stdint.h>

#define HAS_STDIO 0
#define HAS_PRINTF 0
#define HAS_FLOAT 0
#define MAIN_HAS_NORETURN 0
#define SEED_METHOD SEED_ARG
#define ee_printf(...) ((void)0)

typedef int16_t ee_s16;
typedef uint16_t ee_u16;
typedef int32_t ee_s32;
typedef uint8_t ee_u8;
typedef uint32_t ee_u32;
typedef uintptr_t ee_ptr_int;
typedef size_t ee_size_t;
typedef uint32_t CORE_TICKS;

#define align_mem(x) ((void *)(((ee_ptr_int)(x) + 3u) & ~(ee_ptr_int)3u))
typedef struct {
    ee_u8 portable_id;
} core_portable;

#endif
