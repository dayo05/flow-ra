/* Nine independently callable kernels in a single translation unit. The
 * defines instantiate transform sizes and give each public function a name. */
#define bench_kernel polar8
#include "../docbatch/avr/flow/kernel.c"
#undef bench_kernel

#define POLAR_LENGTH 32
#define bench_kernel polar32
#include "../docbatch/avr/flow/cases/natural/polar.c"
#undef bench_kernel
#undef POLAR_LENGTH

#define POLAR_LENGTH 64
#define bench_kernel polar64
#include "../docbatch/avr/flow/cases/natural/polar.c"
#undef bench_kernel
#undef POLAR_LENGTH

#define WHT_LENGTH 8
#define butterfly_stage wht8_stage
#define bench_kernel wht8
#include "../docbatch/avr/flow/cases/natural/hadamard.c"
#undef bench_kernel
#undef butterfly_stage
#undef WHT_LENGTH

#define WHT_LENGTH 16
#define butterfly_stage wht16_stage
#define bench_kernel wht16
#include "../docbatch/avr/flow/cases/natural/hadamard.c"
#undef bench_kernel
#undef butterfly_stage
#undef WHT_LENGTH

#define WHT_LENGTH 32
#define butterfly_stage wht32_stage
#define bench_kernel wht32
#include "../docbatch/avr/flow/cases/natural/hadamard.c"
#undef bench_kernel
#undef butterfly_stage
#undef WHT_LENGTH

#define bench_kernel matrix
#include "../docbatch/avr/flow/cases/natural/matmul.c"
#undef bench_kernel

#define bench_kernel sobel
#include "../docbatch/avr/flow/cases/natural/sobel.c"
#undef bench_kernel

#define bench_kernel mix_columns
#include "../docbatch/avr/flow/cases/mix.c"
#undef bench_kernel
