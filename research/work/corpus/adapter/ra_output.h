#ifndef RA_OUTPUT_H
#define RA_OUTPUT_H
#include <stddef.h>
typedef __UINT32_TYPE__ ra_output_word;

/* Hash only initialized numeric output elements or explicitly sized byte buffers. */
static inline ra_output_word ra_output_bytes(ra_output_word hash, const volatile void *data, size_t n)
{
    const volatile unsigned char *bytes = data;
    for (size_t i = 0; i < n; ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}
#define RA_OUTPUT_SEED 2166136261u
#endif
