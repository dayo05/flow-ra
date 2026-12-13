/*===- TableGen'erated file -------------------------------------*- C++ -*-===*\
|*                                                                            *|
|* Target Library Info Source Fragment                                        *|
|*                                                                            *|
|* Automatically generated file, do not edit!                                 *|
|* From: TargetLibraryInfo.td                                                 *|
|*                                                                            *|
\*===----------------------------------------------------------------------===*/

#ifdef GET_TARGET_LIBRARY_INFO_ENUM
#undef GET_TARGET_LIBRARY_INFO_ENUM

enum LibFunc : unsigned {
  NotLibFunc = 0,
  LibFunc_msvc_new_int,
  LibFunc_msvc_new_int_nothrow,
  LibFunc_msvc_new_longlong,
  LibFunc_msvc_new_longlong_nothrow,
  LibFunc_msvc_delete_ptr32,
  LibFunc_msvc_delete_ptr32_nothrow,
  LibFunc_msvc_delete_ptr32_int,
  LibFunc_msvc_delete_ptr64,
  LibFunc_msvc_delete_ptr64_nothrow,
  LibFunc_msvc_delete_ptr64_longlong,
  LibFunc_msvc_new_array_int,
  LibFunc_msvc_new_array_int_nothrow,
  LibFunc_msvc_new_array_longlong,
  LibFunc_msvc_new_array_longlong_nothrow,
  LibFunc_msvc_delete_array_ptr32,
  LibFunc_msvc_delete_array_ptr32_nothrow,
  LibFunc_msvc_delete_array_ptr32_int,
  LibFunc_msvc_delete_array_ptr64,
  LibFunc_msvc_delete_array_ptr64_nothrow,
  LibFunc_msvc_delete_array_ptr64_longlong,
  LibFunc_under_IO_getc,
  LibFunc_under_IO_putc,
  LibFunc_ZdaPv,
  LibFunc_ZdaPvRKSt9nothrow_t,
  LibFunc_ZdaPvSt11align_val_t,
  LibFunc_ZdaPvSt11align_val_tRKSt9nothrow_t,
  LibFunc_ZdaPvj,
  LibFunc_ZdaPvjSt11align_val_t,
  LibFunc_ZdaPvm,
  LibFunc_ZdaPvmSt11align_val_t,
  LibFunc_ZdlPv,
  LibFunc_ZdlPvRKSt9nothrow_t,
  LibFunc_ZdlPvSt11align_val_t,
  LibFunc_ZdlPvSt11align_val_tRKSt9nothrow_t,
  LibFunc_ZdlPvj,
  LibFunc_ZdlPvjSt11align_val_t,
  LibFunc_ZdlPvm,
  LibFunc_ZdlPvmSt11align_val_t,
  LibFunc_Znaj,
  LibFunc_ZnajRKSt9nothrow_t,
  LibFunc_ZnajSt11align_val_t,
  LibFunc_ZnajSt11align_val_tRKSt9nothrow_t,
  LibFunc_Znam,
  LibFunc_Znam12__hot_cold_t,
  LibFunc_ZnamRKSt9nothrow_t,
  LibFunc_ZnamRKSt9nothrow_t12__hot_cold_t,
  LibFunc_ZnamSt11align_val_t,
  LibFunc_ZnamSt11align_val_t12__hot_cold_t,
  LibFunc_ZnamSt11align_val_tRKSt9nothrow_t,
  LibFunc_ZnamSt11align_val_tRKSt9nothrow_t12__hot_cold_t,
  LibFunc_Znwj,
  LibFunc_ZnwjRKSt9nothrow_t,
  LibFunc_ZnwjSt11align_val_t,
  LibFunc_ZnwjSt11align_val_tRKSt9nothrow_t,
  LibFunc_Znwm,
  LibFunc_Znwm12__hot_cold_t,
  LibFunc_ZnwmRKSt9nothrow_t,
  LibFunc_ZnwmRKSt9nothrow_t12__hot_cold_t,
  LibFunc_ZnwmSt11align_val_t,
  LibFunc_ZnwmSt11align_val_t12__hot_cold_t,
  LibFunc_ZnwmSt11align_val_tRKSt9nothrow_t,
  LibFunc_ZnwmSt11align_val_tRKSt9nothrow_t12__hot_cold_t,
  LibFunc_size_returning_new,
  LibFunc_size_returning_new_hot_cold,
  LibFunc_size_returning_new_aligned,
  LibFunc_size_returning_new_aligned_hot_cold,
  LibFunc_acos_finite,
  LibFunc_acosf_finite,
  LibFunc_acosh_finite,
  LibFunc_acoshf_finite,
  LibFunc_acoshl_finite,
  LibFunc_acosl_finite,
  LibFunc_asin_finite,
  LibFunc_asinf_finite,
  LibFunc_asinl_finite,
  LibFunc_atan2_finite,
  LibFunc_atan2f_finite,
  LibFunc_atan2l_finite,
  LibFunc_atanh_finite,
  LibFunc_atanhf_finite,
  LibFunc_atanhl_finite,
  LibFunc_atomic_load,
  LibFunc_atomic_store,
  LibFunc_cosh_finite,
  LibFunc_coshf_finite,
  LibFunc_coshl_finite,
  LibFunc_cospi,
  LibFunc_cospif,
  LibFunc_cxa_atexit,
  LibFunc_atexit,
  LibFunc_abort,
  LibFunc_exit,
  LibFunc_Exit,
  LibFunc_terminate,
  LibFunc_cxa_throw,
  LibFunc_cxa_guard_abort,
  LibFunc_cxa_guard_acquire,
  LibFunc_cxa_guard_release,
  LibFunc_exp10_finite,
  LibFunc_exp10f_finite,
  LibFunc_exp10l_finite,
  LibFunc_exp2_finite,
  LibFunc_exp2f_finite,
  LibFunc_exp2l_finite,
  LibFunc_exp_finite,
  LibFunc_expf_finite,
  LibFunc_expl_finite,
  LibFunc_dunder_isoc99_scanf,
  LibFunc_dunder_isoc99_sscanf,
  LibFunc_log10_finite,
  LibFunc_log10f_finite,
  LibFunc_log10l_finite,
  LibFunc_log2_finite,
  LibFunc_log2f_finite,
  LibFunc_log2l_finite,
  LibFunc_log_finite,
  LibFunc_logf_finite,
  LibFunc_logl_finite,
  LibFunc_memccpy_chk,
  LibFunc_memcpy_chk,
  LibFunc_memmove_chk,
  LibFunc_mempcpy_chk,
  LibFunc_memset_chk,
  LibFunc_nvvm_reflect,
  LibFunc_pow_finite,
  LibFunc_powf_finite,
  LibFunc_powl_finite,
  LibFunc_sincos_stret,
  LibFunc_sincosf_stret,
  LibFunc_sincospi_stret,
  LibFunc_sincospif_stret,
  LibFunc_sinh_finite,
  LibFunc_sinhf_finite,
  LibFunc_sinhl_finite,
  LibFunc_sinpi,
  LibFunc_sinpif,
  LibFunc_small_fprintf,
  LibFunc_small_printf,
  LibFunc_small_sprintf,
  LibFunc_snprintf_chk,
  LibFunc_sprintf_chk,
  LibFunc_sqrt_finite,
  LibFunc_sqrtf_finite,
  LibFunc_sqrtl_finite,
  LibFunc_stpcpy_chk,
  LibFunc_stpncpy_chk,
  LibFunc_strcat_chk,
  LibFunc_strcpy_chk,
  LibFunc_dunder_strdup,
  LibFunc_strlcat_chk,
  LibFunc_strlcpy_chk,
  LibFunc_strlen_chk,
  LibFunc_strncat_chk,
  LibFunc_strncpy_chk,
  LibFunc_dunder_strndup,
  LibFunc_dunder_strtok_r,
  LibFunc_vsnprintf_chk,
  LibFunc_vsprintf_chk,
  LibFunc_abs,
  LibFunc_access,
  LibFunc_acos,
  LibFunc_acosf,
  LibFunc_acosh,
  LibFunc_acoshf,
  LibFunc_acoshl,
  LibFunc_acosl,
  LibFunc_aligned_alloc,
  LibFunc_asin,
  LibFunc_asinf,
  LibFunc_asinh,
  LibFunc_asinhf,
  LibFunc_asinhl,
  LibFunc_asinl,
  LibFunc_atan,
  LibFunc_atan2,
  LibFunc_atan2f,
  LibFunc_atan2l,
  LibFunc_atanf,
  LibFunc_atanh,
  LibFunc_atanhf,
  LibFunc_atanhl,
  LibFunc_atanl,
  LibFunc_atof,
  LibFunc_atoi,
  LibFunc_atol,
  LibFunc_atoll,
  LibFunc_bcmp,
  LibFunc_bcopy,
  LibFunc_bzero,
  LibFunc_cabs,
  LibFunc_cabsf,
  LibFunc_cabsl,
  LibFunc_calloc,
  LibFunc_cbrt,
  LibFunc_cbrtf,
  LibFunc_cbrtl,
  LibFunc_ceil,
  LibFunc_ceilf,
  LibFunc_ceill,
  LibFunc_cheriot_heap_allocate,
  LibFunc_cheriot_heap_free,
  LibFunc_chmod,
  LibFunc_chown,
  LibFunc_clearerr,
  LibFunc_closedir,
  LibFunc_copysign,
  LibFunc_copysignf,
  LibFunc_copysignl,
  LibFunc_cos,
  LibFunc_cosf,
  LibFunc_cosh,
  LibFunc_coshf,
  LibFunc_coshl,
  LibFunc_cosl,
  LibFunc_ctermid,
  LibFunc_erf,
  LibFunc_erff,
  LibFunc_erfl,
  LibFunc_tgamma,
  LibFunc_tgammaf,
  LibFunc_tgammal,
  LibFunc_execl,
  LibFunc_execle,
  LibFunc_execlp,
  LibFunc_execv,
  LibFunc_execvP,
  LibFunc_execve,
  LibFunc_execvp,
  LibFunc_execvpe,
  LibFunc_exp,
  LibFunc_exp10,
  LibFunc_exp10f,
  LibFunc_exp10l,
  LibFunc_exp2,
  LibFunc_exp2f,
  LibFunc_exp2l,
  LibFunc_expf,
  LibFunc_expl,
  LibFunc_expm1,
  LibFunc_expm1f,
  LibFunc_expm1l,
  LibFunc_fabs,
  LibFunc_fabsf,
  LibFunc_fabsl,
  LibFunc_fclose,
  LibFunc_fdopen,
  LibFunc_feof,
  LibFunc_ferror,
  LibFunc_fflush,
  LibFunc_ffs,
  LibFunc_ffsl,
  LibFunc_ffsll,
  LibFunc_fgetc,
  LibFunc_fgetc_unlocked,
  LibFunc_fgetpos,
  LibFunc_fgets,
  LibFunc_fgets_unlocked,
  LibFunc_fileno,
  LibFunc_fiprintf,
  LibFunc_flockfile,
  LibFunc_floor,
  LibFunc_floorf,
  LibFunc_floorl,
  LibFunc_fls,
  LibFunc_flsl,
  LibFunc_flsll,
  LibFunc_fmax,
  LibFunc_fmaxf,
  LibFunc_fmaxl,
  LibFunc_fmin,
  LibFunc_fminf,
  LibFunc_fminl,
  LibFunc_fmaximum_num,
  LibFunc_fmaximum_numf,
  LibFunc_fmaximum_numl,
  LibFunc_fminimum_num,
  LibFunc_fminimum_numf,
  LibFunc_fminimum_numl,
  LibFunc_fmod,
  LibFunc_fmodf,
  LibFunc_fmodl,
  LibFunc_fopen,
  LibFunc_fopen64,
  LibFunc_fork,
  LibFunc_fprintf,
  LibFunc_fputc,
  LibFunc_fputc_unlocked,
  LibFunc_fputs,
  LibFunc_fputs_unlocked,
  LibFunc_fread,
  LibFunc_fread_unlocked,
  LibFunc_free,
  LibFunc_frexp,
  LibFunc_frexpf,
  LibFunc_frexpl,
  LibFunc_fscanf,
  LibFunc_fseek,
  LibFunc_fseeko,
  LibFunc_fseeko64,
  LibFunc_fsetpos,
  LibFunc_fstat,
  LibFunc_fstat64,
  LibFunc_fstatvfs,
  LibFunc_fstatvfs64,
  LibFunc_ftell,
  LibFunc_ftello,
  LibFunc_ftello64,
  LibFunc_ftrylockfile,
  LibFunc_funlockfile,
  LibFunc_fwrite,
  LibFunc_fwrite_unlocked,
  LibFunc_getc,
  LibFunc_getc_unlocked,
  LibFunc_getchar,
  LibFunc_getchar_unlocked,
  LibFunc_getenv,
  LibFunc_getitimer,
  LibFunc_getlogin_r,
  LibFunc_getpwnam,
  LibFunc_gets,
  LibFunc_gettimeofday,
  LibFunc_htonl,
  LibFunc_htons,
  LibFunc_hypot,
  LibFunc_hypotf,
  LibFunc_hypotl,
  LibFunc_iprintf,
  LibFunc_isascii,
  LibFunc_isdigit,
  LibFunc_labs,
  LibFunc_lchown,
  LibFunc_ldexp,
  LibFunc_ldexpf,
  LibFunc_ldexpl,
  LibFunc_llabs,
  LibFunc_log,
  LibFunc_log10,
  LibFunc_log10f,
  LibFunc_log10l,
  LibFunc_log1p,
  LibFunc_log1pf,
  LibFunc_log1pl,
  LibFunc_log2,
  LibFunc_log2f,
  LibFunc_log2l,
  LibFunc_ilogb,
  LibFunc_ilogbf,
  LibFunc_ilogbl,
  LibFunc_logb,
  LibFunc_logbf,
  LibFunc_logbl,
  LibFunc_logf,
  LibFunc_logl,
  LibFunc_lstat,
  LibFunc_lstat64,
  LibFunc_malloc,
  LibFunc_memalign,
  LibFunc_memccpy,
  LibFunc_memchr,
  LibFunc_memcmp,
  LibFunc_memcpy,
  LibFunc_memmove,
  LibFunc_mempcpy,
  LibFunc_memrchr,
  LibFunc_memset,
  LibFunc_memset_pattern16,
  LibFunc_memset_pattern4,
  LibFunc_memset_pattern8,
  LibFunc_mkdir,
  LibFunc_mktime,
  LibFunc_modf,
  LibFunc_modff,
  LibFunc_modfl,
  LibFunc_nan,
  LibFunc_nanf,
  LibFunc_nanl,
  LibFunc_nearbyint,
  LibFunc_nearbyintf,
  LibFunc_nearbyintl,
  LibFunc_nextafter,
  LibFunc_nextafterf,
  LibFunc_nextafterl,
  LibFunc_nexttoward,
  LibFunc_nexttowardf,
  LibFunc_nexttowardl,
  LibFunc_ntohl,
  LibFunc_ntohs,
  LibFunc_open,
  LibFunc_open64,
  LibFunc_opendir,
  LibFunc_pclose,
  LibFunc_perror,
  LibFunc_popen,
  LibFunc_posix_memalign,
  LibFunc_pow,
  LibFunc_powf,
  LibFunc_powl,
  LibFunc_pread,
  LibFunc_printf,
  LibFunc_putc,
  LibFunc_putc_unlocked,
  LibFunc_putchar,
  LibFunc_putchar_unlocked,
  LibFunc_puts,
  LibFunc_pvalloc,
  LibFunc_pwrite,
  LibFunc_qsort,
  LibFunc_read,
  LibFunc_readlink,
  LibFunc_realloc,
  LibFunc_reallocf,
  LibFunc_reallocarray,
  LibFunc_realpath,
  LibFunc_remainder,
  LibFunc_remainderf,
  LibFunc_remainderl,
  LibFunc_remquo,
  LibFunc_remquof,
  LibFunc_remquol,
  LibFunc_fdim,
  LibFunc_fdimf,
  LibFunc_fdiml,
  LibFunc_remove,
  LibFunc_rename,
  LibFunc_rewind,
  LibFunc_rint,
  LibFunc_rintf,
  LibFunc_rintl,
  LibFunc_rmdir,
  LibFunc_round,
  LibFunc_roundeven,
  LibFunc_roundevenf,
  LibFunc_roundevenl,
  LibFunc_roundf,
  LibFunc_roundl,
  LibFunc_scalbln,
  LibFunc_scalblnf,
  LibFunc_scalblnl,
  LibFunc_scalbn,
  LibFunc_scalbnf,
  LibFunc_scalbnl,
  LibFunc_scanf,
  LibFunc_setbuf,
  LibFunc_setitimer,
  LibFunc_setvbuf,
  LibFunc_sin,
  LibFunc_sinf,
  LibFunc_sinh,
  LibFunc_sinhf,
  LibFunc_sinhl,
  LibFunc_sinl,
  LibFunc_sincos,
  LibFunc_sincosf,
  LibFunc_sincosl,
  LibFunc_siprintf,
  LibFunc_snprintf,
  LibFunc_sprintf,
  LibFunc_sqrt,
  LibFunc_sqrtf,
  LibFunc_sqrtl,
  LibFunc_sscanf,
  LibFunc_stat,
  LibFunc_stat64,
  LibFunc_statvfs,
  LibFunc_statvfs64,
  LibFunc_stpcpy,
  LibFunc_stpncpy,
  LibFunc_strcasecmp,
  LibFunc_strcat,
  LibFunc_strchr,
  LibFunc_strcmp,
  LibFunc_strcoll,
  LibFunc_strcpy,
  LibFunc_strcspn,
  LibFunc_strdup,
  LibFunc_strlcat,
  LibFunc_strlcpy,
  LibFunc_strlen,
  LibFunc_strncasecmp,
  LibFunc_strncat,
  LibFunc_strncmp,
  LibFunc_strncpy,
  LibFunc_strndup,
  LibFunc_strnlen,
  LibFunc_strpbrk,
  LibFunc_strrchr,
  LibFunc_strspn,
  LibFunc_strstr,
  LibFunc_strtod,
  LibFunc_strtof,
  LibFunc_strtok,
  LibFunc_strtok_r,
  LibFunc_strtol,
  LibFunc_strtold,
  LibFunc_strtoll,
  LibFunc_strtoul,
  LibFunc_strtoull,
  LibFunc_strxfrm,
  LibFunc_system,
  LibFunc_tan,
  LibFunc_tanf,
  LibFunc_tanh,
  LibFunc_tanhf,
  LibFunc_tanhl,
  LibFunc_tanl,
  LibFunc_times,
  LibFunc_tmpfile,
  LibFunc_tmpfile64,
  LibFunc_toascii,
  LibFunc_trunc,
  LibFunc_truncf,
  LibFunc_truncl,
  LibFunc_uname,
  LibFunc_ungetc,
  LibFunc_unlink,
  LibFunc_unsetenv,
  LibFunc_utime,
  LibFunc_utimes,
  LibFunc_valloc,
  LibFunc_vec_calloc,
  LibFunc_vec_free,
  LibFunc_vec_malloc,
  LibFunc_vec_realloc,
  LibFunc_vfprintf,
  LibFunc_vfscanf,
  LibFunc_vprintf,
  LibFunc_vscanf,
  LibFunc_vsnprintf,
  LibFunc_vsprintf,
  LibFunc_vsscanf,
  LibFunc_wcslen,
  LibFunc_write,
  NumLibFuncs,
  End_LibFunc = NumLibFuncs,
  Begin_LibFunc = LibFunc_msvc_new_int,
};

#endif // GET_TARGET_LIBRARY_INFO_ENUM

#ifdef GET_TARGET_LIBRARY_INFO_STRING_TABLE
#undef GET_TARGET_LIBRARY_INFO_STRING_TABLE


#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverlength-strings"
#endif
 constexpr char StandardNamesStrTableStorage[] =
  "\0"
  "??2@YAPAXI@Z\0"
  "??2@YAPAXIABUnothrow_t@std@@@Z\0"
  "??2@YAPEAX_K@Z\0"
  "??2@YAPEAX_KAEBUnothrow_t@std@@@Z\0"
  "??3@YAXPAX@Z\0"
  "??3@YAXPAXABUnothrow_t@std@@@Z\0"
  "??3@YAXPAXI@Z\0"
  "??3@YAXPEAX@Z\0"
  "??3@YAXPEAXAEBUnothrow_t@std@@@Z\0"
  "??3@YAXPEAX_K@Z\0"
  "??_U@YAPAXI@Z\0"
  "??_U@YAPAXIABUnothrow_t@std@@@Z\0"
  "??_U@YAPEAX_K@Z\0"
  "??_U@YAPEAX_KAEBUnothrow_t@std@@@Z\0"
  "??_V@YAXPAX@Z\0"
  "??_V@YAXPAXABUnothrow_t@std@@@Z\0"
  "??_V@YAXPAXI@Z\0"
  "??_V@YAXPEAX@Z\0"
  "??_V@YAXPEAXAEBUnothrow_t@std@@@Z\0"
  "??_V@YAXPEAX_K@Z\0"
  "_IO_getc\0"
  "_IO_putc\0"
  "_ZdaPv\0"
  "_ZdaPvRKSt9nothrow_t\0"
  "_ZdaPvSt11align_val_t\0"
  "_ZdaPvSt11align_val_tRKSt9nothrow_t\0"
  "_ZdaPvj\0"
  "_ZdaPvjSt11align_val_t\0"
  "_ZdaPvm\0"
  "_ZdaPvmSt11align_val_t\0"
  "_ZdlPv\0"
  "_ZdlPvRKSt9nothrow_t\0"
  "_ZdlPvSt11align_val_t\0"
  "_ZdlPvSt11align_val_tRKSt9nothrow_t\0"
  "_ZdlPvj\0"
  "_ZdlPvjSt11align_val_t\0"
  "_ZdlPvm\0"
  "_ZdlPvmSt11align_val_t\0"
  "_Znaj\0"
  "_ZnajRKSt9nothrow_t\0"
  "_ZnajSt11align_val_t\0"
  "_ZnajSt11align_val_tRKSt9nothrow_t\0"
  "_Znam\0"
  "_Znam12__hot_cold_t\0"
  "_ZnamRKSt9nothrow_t\0"
  "_ZnamRKSt9nothrow_t12__hot_cold_t\0"
  "_ZnamSt11align_val_t\0"
  "_ZnamSt11align_val_t12__hot_cold_t\0"
  "_ZnamSt11align_val_tRKSt9nothrow_t\0"
  "_ZnamSt11align_val_tRKSt9nothrow_t12__hot_cold_t\0"
  "_Znwj\0"
  "_ZnwjRKSt9nothrow_t\0"
  "_ZnwjSt11align_val_t\0"
  "_ZnwjSt11align_val_tRKSt9nothrow_t\0"
  "_Znwm\0"
  "_Znwm12__hot_cold_t\0"
  "_ZnwmRKSt9nothrow_t\0"
  "_ZnwmRKSt9nothrow_t12__hot_cold_t\0"
  "_ZnwmSt11align_val_t\0"
  "_ZnwmSt11align_val_t12__hot_cold_t\0"
  "_ZnwmSt11align_val_tRKSt9nothrow_t\0"
  "_ZnwmSt11align_val_tRKSt9nothrow_t12__hot_cold_t\0"
  "__size_returning_new\0"
  "__size_returning_new_hot_cold\0"
  "__size_returning_new_aligned\0"
  "__size_returning_new_aligned_hot_cold\0"
  "__acos_finite\0"
  "__acosf_finite\0"
  "__acosh_finite\0"
  "__acoshf_finite\0"
  "__acoshl_finite\0"
  "__acosl_finite\0"
  "__asin_finite\0"
  "__asinf_finite\0"
  "__asinl_finite\0"
  "__atan2_finite\0"
  "__atan2f_finite\0"
  "__atan2l_finite\0"
  "__atanh_finite\0"
  "__atanhf_finite\0"
  "__atanhl_finite\0"
  "__atomic_load\0"
  "__atomic_store\0"
  "__cosh_finite\0"
  "__coshf_finite\0"
  "__coshl_finite\0"
  "__cospi\0"
  "__cospif\0"
  "__cxa_atexit\0"
  "atexit\0"
  "abort\0"
  "exit\0"
  "_Exit\0"
  "_ZSt9terminatev\0"
  "__cxa_throw\0"
  "__cxa_guard_abort\0"
  "__cxa_guard_acquire\0"
  "__cxa_guard_release\0"
  "__exp10_finite\0"
  "__exp10f_finite\0"
  "__exp10l_finite\0"
  "__exp2_finite\0"
  "__exp2f_finite\0"
  "__exp2l_finite\0"
  "__exp_finite\0"
  "__expf_finite\0"
  "__expl_finite\0"
  "__isoc99_scanf\0"
  "__isoc99_sscanf\0"
  "__log10_finite\0"
  "__log10f_finite\0"
  "__log10l_finite\0"
  "__log2_finite\0"
  "__log2f_finite\0"
  "__log2l_finite\0"
  "__log_finite\0"
  "__logf_finite\0"
  "__logl_finite\0"
  "__memccpy_chk\0"
  "__memcpy_chk\0"
  "__memmove_chk\0"
  "__mempcpy_chk\0"
  "__memset_chk\0"
  "__nvvm_reflect\0"
  "__pow_finite\0"
  "__powf_finite\0"
  "__powl_finite\0"
  "__sincos_stret\0"
  "__sincosf_stret\0"
  "__sincospi_stret\0"
  "__sincospif_stret\0"
  "__sinh_finite\0"
  "__sinhf_finite\0"
  "__sinhl_finite\0"
  "__sinpi\0"
  "__sinpif\0"
  "__small_fprintf\0"
  "__small_printf\0"
  "__small_sprintf\0"
  "__snprintf_chk\0"
  "__sprintf_chk\0"
  "__sqrt_finite\0"
  "__sqrtf_finite\0"
  "__sqrtl_finite\0"
  "__stpcpy_chk\0"
  "__stpncpy_chk\0"
  "__strcat_chk\0"
  "__strcpy_chk\0"
  "__strdup\0"
  "__strlcat_chk\0"
  "__strlcpy_chk\0"
  "__strlen_chk\0"
  "__strncat_chk\0"
  "__strncpy_chk\0"
  "__strndup\0"
  "__strtok_r\0"
  "__vsnprintf_chk\0"
  "__vsprintf_chk\0"
  "abs\0"
  "access\0"
  "acos\0"
  "acosf\0"
  "acosh\0"
  "acoshf\0"
  "acoshl\0"
  "acosl\0"
  "aligned_alloc\0"
  "asin\0"
  "asinf\0"
  "asinh\0"
  "asinhf\0"
  "asinhl\0"
  "asinl\0"
  "atan\0"
  "atan2\0"
  "atan2f\0"
  "atan2l\0"
  "atanf\0"
  "atanh\0"
  "atanhf\0"
  "atanhl\0"
  "atanl\0"
  "atof\0"
  "atoi\0"
  "atol\0"
  "atoll\0"
  "bcmp\0"
  "bcopy\0"
  "bzero\0"
  "cabs\0"
  "cabsf\0"
  "cabsl\0"
  "calloc\0"
  "cbrt\0"
  "cbrtf\0"
  "cbrtl\0"
  "ceil\0"
  "ceilf\0"
  "ceill\0"
  "_Z13heap_allocateP7TimeoutU19__sealed_capabilityP24AllocatorCapabilityStatejj\0"
  "_Z9heap_freeU19__sealed_capabilityP24AllocatorCapabilityStatePv\0"
  "chmod\0"
  "chown\0"
  "clearerr\0"
  "closedir\0"
  "copysign\0"
  "copysignf\0"
  "copysignl\0"
  "cos\0"
  "cosf\0"
  "cosh\0"
  "coshf\0"
  "coshl\0"
  "cosl\0"
  "ctermid\0"
  "erf\0"
  "erff\0"
  "erfl\0"
  "tgamma\0"
  "tgammaf\0"
  "tgammal\0"
  "execl\0"
  "execle\0"
  "execlp\0"
  "execv\0"
  "execvP\0"
  "execve\0"
  "execvp\0"
  "execvpe\0"
  "exp\0"
  "exp10\0"
  "exp10f\0"
  "exp10l\0"
  "exp2\0"
  "exp2f\0"
  "exp2l\0"
  "expf\0"
  "expl\0"
  "expm1\0"
  "expm1f\0"
  "expm1l\0"
  "fabs\0"
  "fabsf\0"
  "fabsl\0"
  "fclose\0"
  "fdopen\0"
  "feof\0"
  "ferror\0"
  "fflush\0"
  "ffs\0"
  "ffsl\0"
  "ffsll\0"
  "fgetc\0"
  "fgetc_unlocked\0"
  "fgetpos\0"
  "fgets\0"
  "fgets_unlocked\0"
  "fileno\0"
  "fiprintf\0"
  "flockfile\0"
  "floor\0"
  "floorf\0"
  "floorl\0"
  "fls\0"
  "flsl\0"
  "flsll\0"
  "fmax\0"
  "fmaxf\0"
  "fmaxl\0"
  "fmin\0"
  "fminf\0"
  "fminl\0"
  "fmaximum_num\0"
  "fmaximum_numf\0"
  "fmaximum_numl\0"
  "fminimum_num\0"
  "fminimum_numf\0"
  "fminimum_numl\0"
  "fmod\0"
  "fmodf\0"
  "fmodl\0"
  "fopen\0"
  "fopen64\0"
  "fork\0"
  "fprintf\0"
  "fputc\0"
  "fputc_unlocked\0"
  "fputs\0"
  "fputs_unlocked\0"
  "fread\0"
  "fread_unlocked\0"
  "free\0"
  "frexp\0"
  "frexpf\0"
  "frexpl\0"
  "fscanf\0"
  "fseek\0"
  "fseeko\0"
  "fseeko64\0"
  "fsetpos\0"
  "fstat\0"
  "fstat64\0"
  "fstatvfs\0"
  "fstatvfs64\0"
  "ftell\0"
  "ftello\0"
  "ftello64\0"
  "ftrylockfile\0"
  "funlockfile\0"
  "fwrite\0"
  "fwrite_unlocked\0"
  "getc\0"
  "getc_unlocked\0"
  "getchar\0"
  "getchar_unlocked\0"
  "getenv\0"
  "getitimer\0"
  "getlogin_r\0"
  "getpwnam\0"
  "gets\0"
  "gettimeofday\0"
  "htonl\0"
  "htons\0"
  "hypot\0"
  "hypotf\0"
  "hypotl\0"
  "iprintf\0"
  "isascii\0"
  "isdigit\0"
  "labs\0"
  "lchown\0"
  "ldexp\0"
  "ldexpf\0"
  "ldexpl\0"
  "llabs\0"
  "log\0"
  "log10\0"
  "log10f\0"
  "log10l\0"
  "log1p\0"
  "log1pf\0"
  "log1pl\0"
  "log2\0"
  "log2f\0"
  "log2l\0"
  "ilogb\0"
  "ilogbf\0"
  "ilogbl\0"
  "logb\0"
  "logbf\0"
  "logbl\0"
  "logf\0"
  "logl\0"
  "lstat\0"
  "lstat64\0"
  "malloc\0"
  "memalign\0"
  "memccpy\0"
  "memchr\0"
  "memcmp\0"
  "memcpy\0"
  "memmove\0"
  "mempcpy\0"
  "memrchr\0"
  "memset\0"
  "memset_pattern16\0"
  "memset_pattern4\0"
  "memset_pattern8\0"
  "mkdir\0"
  "mktime\0"
  "modf\0"
  "modff\0"
  "modfl\0"
  "nan\0"
  "nanf\0"
  "nanl\0"
  "nearbyint\0"
  "nearbyintf\0"
  "nearbyintl\0"
  "nextafter\0"
  "nextafterf\0"
  "nextafterl\0"
  "nexttoward\0"
  "nexttowardf\0"
  "nexttowardl\0"
  "ntohl\0"
  "ntohs\0"
  "open\0"
  "open64\0"
  "opendir\0"
  "pclose\0"
  "perror\0"
  "popen\0"
  "posix_memalign\0"
  "pow\0"
  "powf\0"
  "powl\0"
  "pread\0"
  "printf\0"
  "putc\0"
  "putc_unlocked\0"
  "putchar\0"
  "putchar_unlocked\0"
  "puts\0"
  "pvalloc\0"
  "pwrite\0"
  "qsort\0"
  "read\0"
  "readlink\0"
  "realloc\0"
  "reallocf\0"
  "reallocarray\0"
  "realpath\0"
  "remainder\0"
  "remainderf\0"
  "remainderl\0"
  "remquo\0"
  "remquof\0"
  "remquol\0"
  "fdim\0"
  "fdimf\0"
  "fdiml\0"
  "remove\0"
  "rename\0"
  "rewind\0"
  "rint\0"
  "rintf\0"
  "rintl\0"
  "rmdir\0"
  "round\0"
  "roundeven\0"
  "roundevenf\0"
  "roundevenl\0"
  "roundf\0"
  "roundl\0"
  "scalbln\0"
  "scalblnf\0"
  "scalblnl\0"
  "scalbn\0"
  "scalbnf\0"
  "scalbnl\0"
  "scanf\0"
  "setbuf\0"
  "setitimer\0"
  "setvbuf\0"
  "sin\0"
  "sinf\0"
  "sinh\0"
  "sinhf\0"
  "sinhl\0"
  "sinl\0"
  "sincos\0"
  "sincosf\0"
  "sincosl\0"
  "siprintf\0"
  "snprintf\0"
  "sprintf\0"
  "sqrt\0"
  "sqrtf\0"
  "sqrtl\0"
  "sscanf\0"
  "stat\0"
  "stat64\0"
  "statvfs\0"
  "statvfs64\0"
  "stpcpy\0"
  "stpncpy\0"
  "strcasecmp\0"
  "strcat\0"
  "strchr\0"
  "strcmp\0"
  "strcoll\0"
  "strcpy\0"
  "strcspn\0"
  "strdup\0"
  "strlcat\0"
  "strlcpy\0"
  "strlen\0"
  "strncasecmp\0"
  "strncat\0"
  "strncmp\0"
  "strncpy\0"
  "strndup\0"
  "strnlen\0"
  "strpbrk\0"
  "strrchr\0"
  "strspn\0"
  "strstr\0"
  "strtod\0"
  "strtof\0"
  "strtok\0"
  "strtok_r\0"
  "strtol\0"
  "strtold\0"
  "strtoll\0"
  "strtoul\0"
  "strtoull\0"
  "strxfrm\0"
  "system\0"
  "tan\0"
  "tanf\0"
  "tanh\0"
  "tanhf\0"
  "tanhl\0"
  "tanl\0"
  "times\0"
  "tmpfile\0"
  "tmpfile64\0"
  "toascii\0"
  "trunc\0"
  "truncf\0"
  "truncl\0"
  "uname\0"
  "ungetc\0"
  "unlink\0"
  "unsetenv\0"
  "utime\0"
  "utimes\0"
  "valloc\0"
  "vec_calloc\0"
  "vec_free\0"
  "vec_malloc\0"
  "vec_realloc\0"
  "vfprintf\0"
  "vfscanf\0"
  "vprintf\0"
  "vscanf\0"
  "vsnprintf\0"
  "vsprintf\0"
  "vsscanf\0"
  "wcslen\0"
  "write\0"
  ;
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

const llvm::StringTable
TargetLibraryInfoImpl::StandardNamesStrTable = StandardNamesStrTableStorage;

const llvm::StringTable::Offset TargetLibraryInfoImpl::StandardNamesOffsets[533] = {
  0, //
  1, // ??2@YAPAXI@Z
  14, // ??2@YAPAXIABUnothrow_t@std@@@Z
  45, // ??2@YAPEAX_K@Z
  60, // ??2@YAPEAX_KAEBUnothrow_t@std@@@Z
  94, // ??3@YAXPAX@Z
  107, // ??3@YAXPAXABUnothrow_t@std@@@Z
  138, // ??3@YAXPAXI@Z
  152, // ??3@YAXPEAX@Z
  166, // ??3@YAXPEAXAEBUnothrow_t@std@@@Z
  199, // ??3@YAXPEAX_K@Z
  215, // ??_U@YAPAXI@Z
  229, // ??_U@YAPAXIABUnothrow_t@std@@@Z
  261, // ??_U@YAPEAX_K@Z
  277, // ??_U@YAPEAX_KAEBUnothrow_t@std@@@Z
  312, // ??_V@YAXPAX@Z
  326, // ??_V@YAXPAXABUnothrow_t@std@@@Z
  358, // ??_V@YAXPAXI@Z
  373, // ??_V@YAXPEAX@Z
  388, // ??_V@YAXPEAXAEBUnothrow_t@std@@@Z
  422, // ??_V@YAXPEAX_K@Z
  439, // _IO_getc
  448, // _IO_putc
  457, // _ZdaPv
  464, // _ZdaPvRKSt9nothrow_t
  485, // _ZdaPvSt11align_val_t
  507, // _ZdaPvSt11align_val_tRKSt9nothrow_t
  543, // _ZdaPvj
  551, // _ZdaPvjSt11align_val_t
  574, // _ZdaPvm
  582, // _ZdaPvmSt11align_val_t
  605, // _ZdlPv
  612, // _ZdlPvRKSt9nothrow_t
  633, // _ZdlPvSt11align_val_t
  655, // _ZdlPvSt11align_val_tRKSt9nothrow_t
  691, // _ZdlPvj
  699, // _ZdlPvjSt11align_val_t
  722, // _ZdlPvm
  730, // _ZdlPvmSt11align_val_t
  753, // _Znaj
  759, // _ZnajRKSt9nothrow_t
  779, // _ZnajSt11align_val_t
  800, // _ZnajSt11align_val_tRKSt9nothrow_t
  835, // _Znam
  841, // _Znam12__hot_cold_t
  861, // _ZnamRKSt9nothrow_t
  881, // _ZnamRKSt9nothrow_t12__hot_cold_t
  915, // _ZnamSt11align_val_t
  936, // _ZnamSt11align_val_t12__hot_cold_t
  971, // _ZnamSt11align_val_tRKSt9nothrow_t
  1006, // _ZnamSt11align_val_tRKSt9nothrow_t12__hot_cold_t
  1055, // _Znwj
  1061, // _ZnwjRKSt9nothrow_t
  1081, // _ZnwjSt11align_val_t
  1102, // _ZnwjSt11align_val_tRKSt9nothrow_t
  1137, // _Znwm
  1143, // _Znwm12__hot_cold_t
  1163, // _ZnwmRKSt9nothrow_t
  1183, // _ZnwmRKSt9nothrow_t12__hot_cold_t
  1217, // _ZnwmSt11align_val_t
  1238, // _ZnwmSt11align_val_t12__hot_cold_t
  1273, // _ZnwmSt11align_val_tRKSt9nothrow_t
  1308, // _ZnwmSt11align_val_tRKSt9nothrow_t12__hot_cold_t
  1357, // __size_returning_new
  1378, // __size_returning_new_hot_cold
  1408, // __size_returning_new_aligned
  1437, // __size_returning_new_aligned_hot_cold
  1475, // __acos_finite
  1489, // __acosf_finite
  1504, // __acosh_finite
  1519, // __acoshf_finite
  1535, // __acoshl_finite
  1551, // __acosl_finite
  1566, // __asin_finite
  1580, // __asinf_finite
  1595, // __asinl_finite
  1610, // __atan2_finite
  1625, // __atan2f_finite
  1641, // __atan2l_finite
  1657, // __atanh_finite
  1672, // __atanhf_finite
  1688, // __atanhl_finite
  1704, // __atomic_load
  1718, // __atomic_store
  1733, // __cosh_finite
  1747, // __coshf_finite
  1762, // __coshl_finite
  1777, // __cospi
  1785, // __cospif
  1794, // __cxa_atexit
  1807, // atexit
  1814, // abort
  1820, // exit
  1825, // _Exit
  1831, // _ZSt9terminatev
  1847, // __cxa_throw
  1859, // __cxa_guard_abort
  1877, // __cxa_guard_acquire
  1897, // __cxa_guard_release
  1917, // __exp10_finite
  1932, // __exp10f_finite
  1948, // __exp10l_finite
  1964, // __exp2_finite
  1978, // __exp2f_finite
  1993, // __exp2l_finite
  2008, // __exp_finite
  2021, // __expf_finite
  2035, // __expl_finite
  2049, // __isoc99_scanf
  2064, // __isoc99_sscanf
  2080, // __log10_finite
  2095, // __log10f_finite
  2111, // __log10l_finite
  2127, // __log2_finite
  2141, // __log2f_finite
  2156, // __log2l_finite
  2171, // __log_finite
  2184, // __logf_finite
  2198, // __logl_finite
  2212, // __memccpy_chk
  2226, // __memcpy_chk
  2239, // __memmove_chk
  2253, // __mempcpy_chk
  2267, // __memset_chk
  2280, // __nvvm_reflect
  2295, // __pow_finite
  2308, // __powf_finite
  2322, // __powl_finite
  2336, // __sincos_stret
  2351, // __sincosf_stret
  2367, // __sincospi_stret
  2384, // __sincospif_stret
  2402, // __sinh_finite
  2416, // __sinhf_finite
  2431, // __sinhl_finite
  2446, // __sinpi
  2454, // __sinpif
  2463, // __small_fprintf
  2479, // __small_printf
  2494, // __small_sprintf
  2510, // __snprintf_chk
  2525, // __sprintf_chk
  2539, // __sqrt_finite
  2553, // __sqrtf_finite
  2568, // __sqrtl_finite
  2583, // __stpcpy_chk
  2596, // __stpncpy_chk
  2610, // __strcat_chk
  2623, // __strcpy_chk
  2636, // __strdup
  2645, // __strlcat_chk
  2659, // __strlcpy_chk
  2673, // __strlen_chk
  2686, // __strncat_chk
  2700, // __strncpy_chk
  2714, // __strndup
  2724, // __strtok_r
  2735, // __vsnprintf_chk
  2751, // __vsprintf_chk
  2766, // abs
  2770, // access
  2777, // acos
  2782, // acosf
  2788, // acosh
  2794, // acoshf
  2801, // acoshl
  2808, // acosl
  2814, // aligned_alloc
  2828, // asin
  2833, // asinf
  2839, // asinh
  2845, // asinhf
  2852, // asinhl
  2859, // asinl
  2865, // atan
  2870, // atan2
  2876, // atan2f
  2883, // atan2l
  2890, // atanf
  2896, // atanh
  2902, // atanhf
  2909, // atanhl
  2916, // atanl
  2922, // atof
  2927, // atoi
  2932, // atol
  2937, // atoll
  2943, // bcmp
  2948, // bcopy
  2954, // bzero
  2960, // cabs
  2965, // cabsf
  2971, // cabsl
  2977, // calloc
  2984, // cbrt
  2989, // cbrtf
  2995, // cbrtl
  3001, // ceil
  3006, // ceilf
  3012, // ceill
  3018, // _Z13heap_allocateP7TimeoutU19__sealed_capabilityP24AllocatorCapabilityStatejj
  3096, // _Z9heap_freeU19__sealed_capabilityP24AllocatorCapabilityStatePv
  3160, // chmod
  3166, // chown
  3172, // clearerr
  3181, // closedir
  3190, // copysign
  3199, // copysignf
  3209, // copysignl
  3219, // cos
  3223, // cosf
  3228, // cosh
  3233, // coshf
  3239, // coshl
  3245, // cosl
  3250, // ctermid
  3258, // erf
  3262, // erff
  3267, // erfl
  3272, // tgamma
  3279, // tgammaf
  3287, // tgammal
  3295, // execl
  3301, // execle
  3308, // execlp
  3315, // execv
  3321, // execvP
  3328, // execve
  3335, // execvp
  3342, // execvpe
  3350, // exp
  3354, // exp10
  3360, // exp10f
  3367, // exp10l
  3374, // exp2
  3379, // exp2f
  3385, // exp2l
  3391, // expf
  3396, // expl
  3401, // expm1
  3407, // expm1f
  3414, // expm1l
  3421, // fabs
  3426, // fabsf
  3432, // fabsl
  3438, // fclose
  3445, // fdopen
  3452, // feof
  3457, // ferror
  3464, // fflush
  3471, // ffs
  3475, // ffsl
  3480, // ffsll
  3486, // fgetc
  3492, // fgetc_unlocked
  3507, // fgetpos
  3515, // fgets
  3521, // fgets_unlocked
  3536, // fileno
  3543, // fiprintf
  3552, // flockfile
  3562, // floor
  3568, // floorf
  3575, // floorl
  3582, // fls
  3586, // flsl
  3591, // flsll
  3597, // fmax
  3602, // fmaxf
  3608, // fmaxl
  3614, // fmin
  3619, // fminf
  3625, // fminl
  3631, // fmaximum_num
  3644, // fmaximum_numf
  3658, // fmaximum_numl
  3672, // fminimum_num
  3685, // fminimum_numf
  3699, // fminimum_numl
  3713, // fmod
  3718, // fmodf
  3724, // fmodl
  3730, // fopen
  3736, // fopen64
  3744, // fork
  3749, // fprintf
  3757, // fputc
  3763, // fputc_unlocked
  3778, // fputs
  3784, // fputs_unlocked
  3799, // fread
  3805, // fread_unlocked
  3820, // free
  3825, // frexp
  3831, // frexpf
  3838, // frexpl
  3845, // fscanf
  3852, // fseek
  3858, // fseeko
  3865, // fseeko64
  3874, // fsetpos
  3882, // fstat
  3888, // fstat64
  3896, // fstatvfs
  3905, // fstatvfs64
  3916, // ftell
  3922, // ftello
  3929, // ftello64
  3938, // ftrylockfile
  3951, // funlockfile
  3963, // fwrite
  3970, // fwrite_unlocked
  3986, // getc
  3991, // getc_unlocked
  4005, // getchar
  4013, // getchar_unlocked
  4030, // getenv
  4037, // getitimer
  4047, // getlogin_r
  4058, // getpwnam
  4067, // gets
  4072, // gettimeofday
  4085, // htonl
  4091, // htons
  4097, // hypot
  4103, // hypotf
  4110, // hypotl
  4117, // iprintf
  4125, // isascii
  4133, // isdigit
  4141, // labs
  4146, // lchown
  4153, // ldexp
  4159, // ldexpf
  4166, // ldexpl
  4173, // llabs
  4179, // log
  4183, // log10
  4189, // log10f
  4196, // log10l
  4203, // log1p
  4209, // log1pf
  4216, // log1pl
  4223, // log2
  4228, // log2f
  4234, // log2l
  4240, // ilogb
  4246, // ilogbf
  4253, // ilogbl
  4260, // logb
  4265, // logbf
  4271, // logbl
  4277, // logf
  4282, // logl
  4287, // lstat
  4293, // lstat64
  4301, // malloc
  4308, // memalign
  4317, // memccpy
  4325, // memchr
  4332, // memcmp
  4339, // memcpy
  4346, // memmove
  4354, // mempcpy
  4362, // memrchr
  4370, // memset
  4377, // memset_pattern16
  4394, // memset_pattern4
  4410, // memset_pattern8
  4426, // mkdir
  4432, // mktime
  4439, // modf
  4444, // modff
  4450, // modfl
  4456, // nan
  4460, // nanf
  4465, // nanl
  4470, // nearbyint
  4480, // nearbyintf
  4491, // nearbyintl
  4502, // nextafter
  4512, // nextafterf
  4523, // nextafterl
  4534, // nexttoward
  4545, // nexttowardf
  4557, // nexttowardl
  4569, // ntohl
  4575, // ntohs
  4581, // open
  4586, // open64
  4593, // opendir
  4601, // pclose
  4608, // perror
  4615, // popen
  4621, // posix_memalign
  4636, // pow
  4640, // powf
  4645, // powl
  4650, // pread
  4656, // printf
  4663, // putc
  4668, // putc_unlocked
  4682, // putchar
  4690, // putchar_unlocked
  4707, // puts
  4712, // pvalloc
  4720, // pwrite
  4727, // qsort
  4733, // read
  4738, // readlink
  4747, // realloc
  4755, // reallocf
  4764, // reallocarray
  4777, // realpath
  4786, // remainder
  4796, // remainderf
  4807, // remainderl
  4818, // remquo
  4825, // remquof
  4833, // remquol
  4841, // fdim
  4846, // fdimf
  4852, // fdiml
  4858, // remove
  4865, // rename
  4872, // rewind
  4879, // rint
  4884, // rintf
  4890, // rintl
  4896, // rmdir
  4902, // round
  4908, // roundeven
  4918, // roundevenf
  4929, // roundevenl
  4940, // roundf
  4947, // roundl
  4954, // scalbln
  4962, // scalblnf
  4971, // scalblnl
  4980, // scalbn
  4987, // scalbnf
  4995, // scalbnl
  5003, // scanf
  5009, // setbuf
  5016, // setitimer
  5026, // setvbuf
  5034, // sin
  5038, // sinf
  5043, // sinh
  5048, // sinhf
  5054, // sinhl
  5060, // sinl
  5065, // sincos
  5072, // sincosf
  5080, // sincosl
  5088, // siprintf
  5097, // snprintf
  5106, // sprintf
  5114, // sqrt
  5119, // sqrtf
  5125, // sqrtl
  5131, // sscanf
  5138, // stat
  5143, // stat64
  5150, // statvfs
  5158, // statvfs64
  5168, // stpcpy
  5175, // stpncpy
  5183, // strcasecmp
  5194, // strcat
  5201, // strchr
  5208, // strcmp
  5215, // strcoll
  5223, // strcpy
  5230, // strcspn
  5238, // strdup
  5245, // strlcat
  5253, // strlcpy
  5261, // strlen
  5268, // strncasecmp
  5280, // strncat
  5288, // strncmp
  5296, // strncpy
  5304, // strndup
  5312, // strnlen
  5320, // strpbrk
  5328, // strrchr
  5336, // strspn
  5343, // strstr
  5350, // strtod
  5357, // strtof
  5364, // strtok
  5371, // strtok_r
  5380, // strtol
  5387, // strtold
  5395, // strtoll
  5403, // strtoul
  5411, // strtoull
  5420, // strxfrm
  5428, // system
  5435, // tan
  5439, // tanf
  5444, // tanh
  5449, // tanhf
  5455, // tanhl
  5461, // tanl
  5466, // times
  5472, // tmpfile
  5480, // tmpfile64
  5490, // toascii
  5498, // trunc
  5504, // truncf
  5511, // truncl
  5518, // uname
  5524, // ungetc
  5531, // unlink
  5538, // unsetenv
  5547, // utime
  5553, // utimes
  5560, // valloc
  5567, // vec_calloc
  5578, // vec_free
  5587, // vec_malloc
  5598, // vec_realloc
  5610, // vfprintf
  5619, // vfscanf
  5627, // vprintf
  5635, // vscanf
  5642, // vsnprintf
  5652, // vsprintf
  5661, // vsscanf
  5669, // wcslen
  5676, // write
};
const uint8_t TargetLibraryInfoImpl::StandardNamesSizeTable[533] = {
  0,
  12,
  30,
  14,
  33,
  12,
  30,
  13,
  13,
  32,
  15,
  13,
  31,
  15,
  34,
  13,
  31,
  14,
  14,
  33,
  16,
  8,
  8,
  6,
  20,
  21,
  35,
  7,
  22,
  7,
  22,
  6,
  20,
  21,
  35,
  7,
  22,
  7,
  22,
  5,
  19,
  20,
  34,
  5,
  19,
  19,
  33,
  20,
  34,
  34,
  48,
  5,
  19,
  20,
  34,
  5,
  19,
  19,
  33,
  20,
  34,
  34,
  48,
  20,
  29,
  28,
  37,
  13,
  14,
  14,
  15,
  15,
  14,
  13,
  14,
  14,
  14,
  15,
  15,
  14,
  15,
  15,
  13,
  14,
  13,
  14,
  14,
  7,
  8,
  12,
  6,
  5,
  4,
  5,
  15,
  11,
  17,
  19,
  19,
  14,
  15,
  15,
  13,
  14,
  14,
  12,
  13,
  13,
  14,
  15,
  14,
  15,
  15,
  13,
  14,
  14,
  12,
  13,
  13,
  13,
  12,
  13,
  13,
  12,
  14,
  12,
  13,
  13,
  14,
  15,
  16,
  17,
  13,
  14,
  14,
  7,
  8,
  15,
  14,
  15,
  14,
  13,
  13,
  14,
  14,
  12,
  13,
  12,
  12,
  8,
  13,
  13,
  12,
  13,
  13,
  9,
  10,
  15,
  14,
  3,
  6,
  4,
  5,
  5,
  6,
  6,
  5,
  13,
  4,
  5,
  5,
  6,
  6,
  5,
  4,
  5,
  6,
  6,
  5,
  5,
  6,
  6,
  5,
  4,
  4,
  4,
  5,
  4,
  5,
  5,
  4,
  5,
  5,
  6,
  4,
  5,
  5,
  4,
  5,
  5,
  77,
  63,
  5,
  5,
  8,
  8,
  8,
  9,
  9,
  3,
  4,
  4,
  5,
  5,
  4,
  7,
  3,
  4,
  4,
  6,
  7,
  7,
  5,
  6,
  6,
  5,
  6,
  6,
  6,
  7,
  3,
  5,
  6,
  6,
  4,
  5,
  5,
  4,
  4,
  5,
  6,
  6,
  4,
  5,
  5,
  6,
  6,
  4,
  6,
  6,
  3,
  4,
  5,
  5,
  14,
  7,
  5,
  14,
  6,
  8,
  9,
  5,
  6,
  6,
  3,
  4,
  5,
  4,
  5,
  5,
  4,
  5,
  5,
  12,
  13,
  13,
  12,
  13,
  13,
  4,
  5,
  5,
  5,
  7,
  4,
  7,
  5,
  14,
  5,
  14,
  5,
  14,
  4,
  5,
  6,
  6,
  6,
  5,
  6,
  8,
  7,
  5,
  7,
  8,
  10,
  5,
  6,
  8,
  12,
  11,
  6,
  15,
  4,
  13,
  7,
  16,
  6,
  9,
  10,
  8,
  4,
  12,
  5,
  5,
  5,
  6,
  6,
  7,
  7,
  7,
  4,
  6,
  5,
  6,
  6,
  5,
  3,
  5,
  6,
  6,
  5,
  6,
  6,
  4,
  5,
  5,
  5,
  6,
  6,
  4,
  5,
  5,
  4,
  4,
  5,
  7,
  6,
  8,
  7,
  6,
  6,
  6,
  7,
  7,
  7,
  6,
  16,
  15,
  15,
  5,
  6,
  4,
  5,
  5,
  3,
  4,
  4,
  9,
  10,
  10,
  9,
  10,
  10,
  10,
  11,
  11,
  5,
  5,
  4,
  6,
  7,
  6,
  6,
  5,
  14,
  3,
  4,
  4,
  5,
  6,
  4,
  13,
  7,
  16,
  4,
  7,
  6,
  5,
  4,
  8,
  7,
  8,
  12,
  8,
  9,
  10,
  10,
  6,
  7,
  7,
  4,
  5,
  5,
  6,
  6,
  6,
  4,
  5,
  5,
  5,
  5,
  9,
  10,
  10,
  6,
  6,
  7,
  8,
  8,
  6,
  7,
  7,
  5,
  6,
  9,
  7,
  3,
  4,
  4,
  5,
  5,
  4,
  6,
  7,
  7,
  8,
  8,
  7,
  4,
  5,
  5,
  6,
  4,
  6,
  7,
  9,
  6,
  7,
  10,
  6,
  6,
  6,
  7,
  6,
  7,
  6,
  7,
  7,
  6,
  11,
  7,
  7,
  7,
  7,
  7,
  7,
  7,
  6,
  6,
  6,
  6,
  6,
  8,
  6,
  7,
  7,
  7,
  8,
  7,
  6,
  3,
  4,
  4,
  5,
  5,
  4,
  5,
  7,
  9,
  7,
  5,
  6,
  6,
  5,
  6,
  6,
  8,
  5,
  6,
  6,
  10,
  8,
  10,
  11,
  8,
  7,
  7,
  6,
  9,
  8,
  7,
  6,
  5,
};

#endif // GET_TARGET_LIBRARY_INFO_STRING_TABLE

#ifdef GET_TARGET_LIBRARY_INFO_IMPL_DECL
#undef GET_TARGET_LIBRARY_INFO_IMPL_DECL

LLVM_ABI static const llvm::StringTable StandardNamesStrTable;
LLVM_ABI static const llvm::StringTable::Offset StandardNamesOffsets[533];
LLVM_ABI static const uint8_t StandardNamesSizeTable[533];

#endif // GET_TARGET_LIBRARY_INFO_IMPL_DECL

#ifdef GET_TARGET_LIBRARY_INFO_SIGNATURE_TABLE
#undef GET_TARGET_LIBRARY_INFO_SIGNATURE_TABLE

enum FuncArgTypeID : char {
  NoFuncArgType = 0,
  Void,
  Bool,
  Int16,
  Int32,
  Int,
  IntPlus,
  Long,
  IntX,
  Int64,
  LLong,
  SizeT,
  SSizeT,
  Flt,
  Dbl,
  LDbl,
  Floating,
  Ptr,
  Struct,
  Ellip,
  Same,
};
static const FuncArgTypeID SignatureTable[] = {
  /* 0 */ Ptr, Long, Long, Bool, NoFuncArgType,
  /* 5 */ Ptr, Long, Bool, NoFuncArgType,
  /* 9 */ Ptr, Long, Long, Ptr, Bool, NoFuncArgType,
  /* 15 */ Ptr, Long, Ptr, Bool, NoFuncArgType,
  /* 20 */ Dbl, Dbl, Dbl, NoFuncArgType,
  /* 24 */ Int, Dbl, NoFuncArgType,
  /* 27 */ Int, Ptr, Int, Ellip, NoFuncArgType,
  /* 32 */ Int, Ptr, Ellip, NoFuncArgType,
  /* 36 */ Int, Ptr, Ptr, Ellip, NoFuncArgType,
  /* 41 */ Int, Ptr, Int, SizeT, Ptr, Ellip, NoFuncArgType,
  /* 48 */ Int, Ptr, SizeT, Int, SizeT, Ptr, Ellip, NoFuncArgType,
  /* 56 */ Int, Ptr, SizeT, Ptr, Ellip, NoFuncArgType,
  /* 62 */ Flt, Flt, Flt, NoFuncArgType,
  /* 66 */ Int, Flt, NoFuncArgType,
  /* 69 */ Dbl, Dbl, Int, NoFuncArgType,
  /* 73 */ Flt, Flt, Int, NoFuncArgType,
  /* 77 */ Void, Ptr, Int, Int, NoFuncArgType,
  /* 82 */ Int, Ptr, Int64, Int, NoFuncArgType,
  /* 87 */ Int, Ptr, IntX, Int, NoFuncArgType,
  /* 92 */ LDbl, LDbl, Int, NoFuncArgType,
  /* 96 */ Int, Ptr, Long, Int, NoFuncArgType,
  /* 101 */ Int, Ptr, Int, NoFuncArgType,
  /* 105 */ LLong, Ptr, Ptr, Int, NoFuncArgType,
  /* 110 */ Long, Ptr, Ptr, Int, NoFuncArgType,
  /* 115 */ Void, SizeT, Ptr, Ptr, Int, NoFuncArgType,
  /* 121 */ Void, Ptr, Int, NoFuncArgType,
  /* 125 */ Void, Int, NoFuncArgType,
  /* 128 */ Int16, Int16, NoFuncArgType,
  /* 131 */ Int32, Int32, NoFuncArgType,
  /* 134 */ Ptr, Ptr, Ptr, SizeT, Int32, NoFuncArgType,
  /* 140 */ Void, Ptr, IntPlus, NoFuncArgType,
  /* 144 */ SSizeT, Int, Ptr, SizeT, IntPlus, NoFuncArgType,
  /* 150 */ Int, Ptr, IntX, IntX, NoFuncArgType,
  /* 155 */ Int, Ptr, IntX, NoFuncArgType,
  /* 159 */ Dbl, Dbl, LDbl, NoFuncArgType,
  /* 163 */ Flt, Flt, LDbl, NoFuncArgType,
  /* 167 */ Int, LDbl, NoFuncArgType,
  /* 170 */ LDbl, LDbl, LDbl, NoFuncArgType,
  /* 174 */ Int, LLong, NoFuncArgType,
  /* 177 */ LLong, LLong, NoFuncArgType,
  /* 180 */ Void, Ptr, LLong, NoFuncArgType,
  /* 184 */ Dbl, Dbl, Long, NoFuncArgType,
  /* 188 */ Flt, Flt, Long, NoFuncArgType,
  /* 192 */ Int, Long, NoFuncArgType,
  /* 195 */ LDbl, LDbl, Long, NoFuncArgType,
  /* 199 */ Void, Ptr, Long, Long, NoFuncArgType,
  /* 204 */ Void, Ptr, Long, NoFuncArgType,
  /* 208 */ Dbl, Dbl, Dbl, Ptr, NoFuncArgType,
  /* 213 */ Flt, Flt, Flt, Ptr, NoFuncArgType,
  /* 218 */ Ptr, Int, Int, Ptr, NoFuncArgType,
  /* 223 */ Ptr, Ptr, Int, Ptr, NoFuncArgType,
  /* 228 */ Int64, Ptr, NoFuncArgType,
  /* 231 */ Void, Ptr, IntPlus, Ptr, NoFuncArgType,
  /* 236 */ LDbl, LDbl, LDbl, Ptr, NoFuncArgType,
  /* 241 */ Ptr, LLong, Ptr, NoFuncArgType,
  /* 245 */ Ptr, Long, Long, Ptr, NoFuncArgType,
  /* 250 */ Ptr, Long, Ptr, NoFuncArgType,
  /* 254 */ Void, Dbl, Ptr, Ptr, NoFuncArgType,
  /* 259 */ Void, Flt, Ptr, Ptr, NoFuncArgType,
  /* 264 */ Int, Int, Ptr, Ptr, NoFuncArgType,
  /* 269 */ Void, LDbl, Ptr, Ptr, NoFuncArgType,
  /* 274 */ Int, Ptr, Ptr, Ptr, NoFuncArgType,
  /* 279 */ Ptr, Ptr, Ptr, Ptr, NoFuncArgType,
  /* 284 */ Void, Ptr, Ptr, Ptr, NoFuncArgType,
  /* 289 */ Int, Ptr, Int, SizeT, Ptr, Ptr, NoFuncArgType,
  /* 296 */ Int, Ptr, SizeT, Int, SizeT, Ptr, Ptr, NoFuncArgType,
  /* 304 */ Int, Ptr, SizeT, Ptr, Ptr, NoFuncArgType,
  /* 310 */ Void, Ptr, Ptr, NoFuncArgType,
  /* 314 */ SizeT, Ptr, SizeT, SizeT, Ptr, NoFuncArgType,
  /* 320 */ Void, Ptr, SizeT, SizeT, Ptr, NoFuncArgType,
  /* 326 */ Void, Ptr, NoFuncArgType,
  /* 329 */ Long, Same, NoFuncArgType,
  /* 332 */ Floating, Same, Same, NoFuncArgType,
  /* 336 */ Int, Ptr, Ptr, Int, SizeT, NoFuncArgType,
  /* 342 */ Ptr, Ptr, Ptr, Int, SizeT, NoFuncArgType,
  /* 348 */ SSizeT, Int, Ptr, SizeT, NoFuncArgType,
  /* 353 */ Int, Ptr, Ptr, SizeT, NoFuncArgType,
  /* 358 */ Ptr, Ptr, Ptr, SizeT, NoFuncArgType,
  /* 363 */ SSizeT, Ptr, Ptr, SizeT, NoFuncArgType,
  /* 368 */ SizeT, Ptr, Ptr, SizeT, NoFuncArgType,
  /* 373 */ Void, Ptr, Ptr, SizeT, NoFuncArgType,
  /* 378 */ SizeT, Ptr, SizeT, NoFuncArgType,
  /* 382 */ Void, Ptr, SizeT, NoFuncArgType,
  /* 386 */ Ptr, Ptr, Ptr, Int, SizeT, SizeT, NoFuncArgType,
  /* 393 */ Int, Ptr, SizeT, SizeT, NoFuncArgType,
  /* 398 */ Ptr, Ptr, Ptr, SizeT, SizeT, NoFuncArgType,
  /* 404 */ SizeT, Ptr, Ptr, SizeT, SizeT, NoFuncArgType,
  /* 410 */ Void, NoFuncArgType,
};
static const uint16_t SignatureOffset[] = {
  410, //
  102, // msvc_new_int
  224, // msvc_new_int_nothrow
  181, // msvc_new_longlong
  241, // msvc_new_longlong_nothrow
  326, // msvc_delete_ptr32
  310, // msvc_delete_ptr32_nothrow
  121, // msvc_delete_ptr32_int
  326, // msvc_delete_ptr64
  310, // msvc_delete_ptr64_nothrow
  180, // msvc_delete_ptr64_longlong
  102, // msvc_new_array_int
  224, // msvc_new_array_int_nothrow
  181, // msvc_new_array_longlong
  241, // msvc_new_array_longlong_nothrow
  326, // msvc_delete_array_ptr32
  310, // msvc_delete_array_ptr32_nothrow
  121, // msvc_delete_array_ptr32_int
  326, // msvc_delete_array_ptr64
  310, // msvc_delete_array_ptr64_nothrow
  180, // msvc_delete_array_ptr64_longlong
  220, // under_IO_getc
  219, // under_IO_putc
  326, // ZdaPv
  310, // ZdaPvRKSt9nothrow_t
  140, // ZdaPvSt11align_val_t
  231, // ZdaPvSt11align_val_tRKSt9nothrow_t
  121, // ZdaPvj
  77, // ZdaPvjSt11align_val_t
  204, // ZdaPvm
  199, // ZdaPvmSt11align_val_t
  326, // ZdlPv
  310, // ZdlPvRKSt9nothrow_t
  140, // ZdlPvSt11align_val_t
  231, // ZdlPvSt11align_val_tRKSt9nothrow_t
  121, // ZdlPvj
  77, // ZdlPvjSt11align_val_t
  204, // ZdlPvm
  199, // ZdlPvmSt11align_val_t
  102, // Znaj
  224, // ZnajRKSt9nothrow_t
  78, // ZnajSt11align_val_t
  218, // ZnajSt11align_val_tRKSt9nothrow_t
  205, // Znam
  5, // Znam12__hot_cold_t
  250, // ZnamRKSt9nothrow_t
  15, // ZnamRKSt9nothrow_t12__hot_cold_t
  200, // ZnamSt11align_val_t
  0, // ZnamSt11align_val_t12__hot_cold_t
  245, // ZnamSt11align_val_tRKSt9nothrow_t
  9, // ZnamSt11align_val_tRKSt9nothrow_t12__hot_cold_t
  102, // Znwj
  224, // ZnwjRKSt9nothrow_t
  78, // ZnwjSt11align_val_t
  218, // ZnwjSt11align_val_tRKSt9nothrow_t
  205, // Znwm
  5, // Znwm12__hot_cold_t
  250, // ZnwmRKSt9nothrow_t
  15, // ZnwmRKSt9nothrow_t12__hot_cold_t
  200, // ZnwmSt11align_val_t
  0, // ZnwmSt11align_val_t12__hot_cold_t
  245, // ZnwmSt11align_val_tRKSt9nothrow_t
  9, // ZnwmSt11align_val_tRKSt9nothrow_t12__hot_cold_t
  4, // size_returning_new
  4, // size_returning_new_hot_cold
  4, // size_returning_new_aligned
  4, // size_returning_new_aligned_hot_cold
  21, // acos_finite
  63, // acosf_finite
  21, // acosh_finite
  63, // acoshf_finite
  171, // acoshl_finite
  171, // acosl_finite
  21, // asin_finite
  63, // asinf_finite
  171, // asinl_finite
  20, // atan2_finite
  62, // atan2f_finite
  170, // atan2l_finite
  21, // atanh_finite
  63, // atanhf_finite
  171, // atanhl_finite
  115, // atomic_load
  115, // atomic_store
  21, // cosh_finite
  63, // coshf_finite
  171, // coshl_finite
  21, // cospi
  63, // cospif
  274, // cxa_atexit
  220, // atexit
  410, // abort
  125, // exit
  125, // Exit
  410, // terminate
  284, // cxa_throw
  326, // cxa_guard_abort
  220, // cxa_guard_acquire
  326, // cxa_guard_release
  21, // exp10_finite
  63, // exp10f_finite
  171, // exp10l_finite
  21, // exp2_finite
  63, // exp2f_finite
  171, // exp2l_finite
  21, // exp_finite
  63, // expf_finite
  171, // expl_finite
  32, // dunder_isoc99_scanf
  36, // dunder_isoc99_sscanf
  21, // log10_finite
  63, // log10f_finite
  171, // log10l_finite
  21, // log2_finite
  63, // log2f_finite
  171, // log2l_finite
  21, // log_finite
  63, // logf_finite
  171, // logl_finite
  386, // memccpy_chk
  398, // memcpy_chk
  398, // memmove_chk
  398, // mempcpy_chk
  387, // memset_chk
  220, // nvvm_reflect
  20, // pow_finite
  62, // powf_finite
  170, // powl_finite
  4, // sincos_stret
  4, // sincosf_stret
  4, // sincospi_stret
  4, // sincospif_stret
  21, // sinh_finite
  63, // sinhf_finite
  171, // sinhl_finite
  21, // sinpi
  63, // sinpif
  36, // small_fprintf
  32, // small_printf
  36, // small_sprintf
  48, // snprintf_chk
  41, // sprintf_chk
  21, // sqrt_finite
  63, // sqrtf_finite
  171, // sqrtl_finite
  358, // stpcpy_chk
  398, // stpncpy_chk
  358, // strcat_chk
  358, // strcpy_chk
  256, // dunder_strdup
  404, // strlcat_chk
  404, // strlcpy_chk
  378, // strlen_chk
  398, // strncat_chk
  398, // strncpy_chk
  354, // dunder_strndup
  279, // dunder_strtok_r
  296, // vsnprintf_chk
  289, // vsprintf_chk
  79, // abs
  101, // access
  21, // acos
  63, // acosf
  21, // acosh
  63, // acoshf
  171, // acoshl
  171, // acosl
  394, // aligned_alloc
  21, // asin
  63, // asinf
  21, // asinh
  63, // asinhf
  171, // asinhl
  171, // asinl
  21, // atan
  20, // atan2
  62, // atan2f
  170, // atan2l
  63, // atanf
  21, // atanh
  63, // atanhf
  171, // atanhl
  171, // atanl
  210, // atof
  220, // atoi
  247, // atol
  242, // atoll
  353, // bcmp
  373, // bcopy
  382, // bzero
  4, // cabs
  4, // cabsf
  4, // cabsl
  394, // calloc
  21, // cbrt
  63, // cbrtf
  171, // cbrtl
  21, // ceil
  63, // ceilf
  171, // ceill
  134, // cheriot_heap_allocate
  265, // cheriot_heap_free
  155, // chmod
  150, // chown
  326, // clearerr
  220, // closedir
  20, // copysign
  62, // copysignf
  170, // copysignl
  21, // cos
  63, // cosf
  21, // cosh
  63, // coshf
  171, // coshl
  171, // cosl
  256, // ctermid
  21, // erf
  63, // erff
  171, // erfl
  21, // tgamma
  63, // tgammaf
  171, // tgammal
  36, // execl
  36, // execle
  36, // execlp
  265, // execv
  274, // execvP
  274, // execve
  265, // execvp
  274, // execvpe
  21, // exp
  21, // exp10
  63, // exp10f
  171, // exp10l
  21, // exp2
  63, // exp2f
  171, // exp2l
  63, // expf
  171, // expl
  21, // expm1
  63, // expm1f
  171, // expm1l
  21, // fabs
  63, // fabsf
  171, // fabsl
  220, // fclose
  224, // fdopen
  220, // feof
  220, // ferror
  220, // fflush
  79, // ffs
  192, // ffsl
  174, // ffsll
  220, // fgetc
  220, // fgetc_unlocked
  265, // fgetpos
  223, // fgets
  223, // fgets_unlocked
  220, // fileno
  36, // fiprintf
  326, // flockfile
  21, // floor
  63, // floorf
  171, // floorl
  79, // fls
  192, // flsl
  174, // flsll
  332, // fmax
  332, // fmaxf
  332, // fmaxl
  332, // fmin
  332, // fminf
  332, // fminl
  332, // fmaximum_num
  332, // fmaximum_numf
  332, // fmaximum_numl
  332, // fminimum_num
  332, // fminimum_numf
  332, // fminimum_numl
  20, // fmod
  62, // fmodf
  170, // fmodl
  275, // fopen
  275, // fopen64
  71, // fork
  36, // fprintf
  219, // fputc
  219, // fputc_unlocked
  265, // fputs
  265, // fputs_unlocked
  314, // fread
  314, // fread_unlocked
  326, // free
  209, // frexp
  214, // frexpf
  237, // frexpl
  36, // fscanf
  96, // fseek
  87, // fseeko
  82, // fseeko64
  265, // fsetpos
  219, // fstat
  219, // fstat64
  219, // fstatvfs
  219, // fstatvfs64
  247, // ftell
  233, // ftello
  228, // ftello64
  220, // ftrylockfile
  326, // funlockfile
  314, // fwrite
  314, // fwrite_unlocked
  220, // getc
  220, // getc_unlocked
  71, // getchar
  71, // getchar_unlocked
  256, // getenv
  219, // getitimer
  349, // getlogin_r
  256, // getpwnam
  256, // gets
  265, // gettimeofday
  131, // htonl
  128, // htons
  20, // hypot
  62, // hypotf
  170, // hypotl
  32, // iprintf
  79, // isascii
  79, // isdigit
  329, // labs
  150, // lchown
  69, // ldexp
  73, // ldexpf
  92, // ldexpl
  177, // llabs
  21, // log
  21, // log10
  63, // log10f
  171, // log10l
  21, // log1p
  63, // log1pf
  171, // log1pl
  21, // log2
  63, // log2f
  171, // log2l
  24, // ilogb
  66, // ilogbf
  167, // ilogbl
  21, // logb
  63, // logbf
  171, // logbl
  63, // logf
  171, // logl
  265, // lstat
  265, // lstat64
  350, // malloc
  394, // memalign
  342, // memccpy
  337, // memchr
  353, // memcmp
  358, // memcpy
  358, // memmove
  358, // mempcpy
  337, // memrchr
  337, // memset
  373, // memset_pattern16
  373, // memset_pattern4
  373, // memset_pattern8
  155, // mkdir
  233, // mktime
  209, // modf
  214, // modff
  237, // modfl
  210, // nan
  215, // nanf
  238, // nanl
  21, // nearbyint
  63, // nearbyintf
  171, // nearbyintl
  20, // nextafter
  62, // nextafterf
  170, // nextafterl
  159, // nexttoward
  163, // nexttowardf
  170, // nexttowardl
  131, // ntohl
  128, // ntohs
  27, // open
  27, // open64
  256, // opendir
  220, // pclose
  326, // perror
  275, // popen
  393, // posix_memalign
  20, // pow
  62, // powf
  170, // powl
  144, // pread
  32, // printf
  219, // putc
  219, // putc_unlocked
  79, // putchar
  79, // putchar_unlocked
  220, // puts
  350, // pvalloc
  144, // pwrite
  320, // qsort
  348, // read
  363, // readlink
  354, // realloc
  354, // reallocf
  399, // reallocarray
  275, // realpath
  20, // remainder
  62, // remainderf
  170, // remainderl
  208, // remquo
  213, // remquof
  236, // remquol
  20, // fdim
  62, // fdimf
  170, // fdiml
  220, // remove
  265, // rename
  326, // rewind
  21, // rint
  63, // rintf
  171, // rintl
  220, // rmdir
  21, // round
  21, // roundeven
  63, // roundevenf
  171, // roundevenl
  63, // roundf
  171, // roundl
  184, // scalbln
  188, // scalblnf
  195, // scalblnl
  69, // scalbn
  73, // scalbnf
  92, // scalbnl
  32, // scanf
  310, // setbuf
  264, // setitimer
  336, // setvbuf
  21, // sin
  63, // sinf
  21, // sinh
  63, // sinhf
  171, // sinhl
  171, // sinl
  254, // sincos
  259, // sincosf
  269, // sincosl
  36, // siprintf
  56, // snprintf
  36, // sprintf
  21, // sqrt
  63, // sqrtf
  171, // sqrtl
  36, // sscanf
  265, // stat
  265, // stat64
  265, // statvfs
  265, // statvfs64
  275, // stpcpy
  358, // stpncpy
  265, // strcasecmp
  275, // strcat
  106, // strchr
  265, // strcmp
  265, // strcoll
  275, // strcpy
  292, // strcspn
  256, // strdup
  368, // strlcat
  368, // strlcpy
  317, // strlen
  353, // strncasecmp
  358, // strncat
  353, // strncmp
  358, // strncpy
  354, // strndup
  378, // strnlen
  275, // strpbrk
  106, // strrchr
  292, // strspn
  275, // strstr
  255, // strtod
  260, // strtof
  275, // strtok
  279, // strtok_r
  110, // strtol
  270, // strtold
  105, // strtoll
  110, // strtoul
  105, // strtoull
  368, // strxfrm
  220, // system
  21, // tan
  63, // tanf
  21, // tanh
  63, // tanhf
  171, // tanhl
  171, // tanl
  233, // times
  211, // tmpfile
  211, // tmpfile64
  79, // toascii
  21, // trunc
  63, // truncf
  171, // truncl
  220, // uname
  219, // ungetc
  220, // unlink
  220, // unsetenv
  265, // utime
  265, // utimes
  350, // valloc
  394, // vec_calloc
  326, // vec_free
  350, // vec_malloc
  354, // vec_realloc
  274, // vfprintf
  274, // vfscanf
  265, // vprintf
  265, // vscanf
  304, // vsnprintf
  274, // vsprintf
  274, // vsscanf
  317, // wcslen
  348, // write
};

#endif // GET_TARGET_LIBRARY_INFO_SIGNATURE_TABLE

