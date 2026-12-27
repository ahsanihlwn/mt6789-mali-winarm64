#ifndef ARM64_STL_COMPAT_H
#define ARM64_STL_COMPAT_H
#ifdef __clang__
static __inline unsigned __int32 __load_acquire32(const volatile unsigned __int32 *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static __inline unsigned __int64 __load_acquire64(const volatile unsigned __int64 *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
#endif
#endif
