/*
 * Extra ARM64 C++ / CRT / Win32 ABI shims for self-contained native ARM64
 * Clang 24 + LLVM 24 + PanCL OpenCL 3.0 ICD (ZERO MSVCP140/VCRUNTIME140,
 * ZERO Prism). Brand-new file — leaves windrv/mesa/runtime/* untouched.
 *
 * SPDX-License-Identifier: MIT
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

extern "C" void __cdecl __chkstk(void);

extern "C" void __cdecl _alloca_probe(void) { __chkstk(); }
extern "C" int __cdecl _purecall(void) { abort(); }

/* SEH specific handler (forwarded to ntdll's __C_specific_handler) */
extern "C" EXCEPTION_DISPOSITION __cdecl
__C_specific_handler(struct _EXCEPTION_RECORD *ExceptionRecord,
                     void *EstablisherFrame,
                     struct _CONTEXT *ContextRecord,
                     struct _DISPATCHER_CONTEXT *DispatcherContext)
{
   typedef EXCEPTION_DISPOSITION (__cdecl *pfn_t)(
       struct _EXCEPTION_RECORD *, void *, struct _CONTEXT *, struct _DISPATCHER_CONTEXT *);
   static pfn_t fn = nullptr;
   if (!fn) {
      HMODULE h = GetModuleHandleW(L"ntdll.dll");
      if (h)
         fn = reinterpret_cast<pfn_t>(GetProcAddress(h, "__C_specific_handler"));
   }
   return fn ? fn(ExceptionRecord, EstablisherFrame, ContextRecord, DispatcherContext)
             : ExceptionContinueSearch;
}

/* MSVC std::call_once Win32 InitOnce adapters */
extern "C" int __stdcall
__std_init_once_begin_initialize_clr(void *once, unsigned long flags,
                                     int *pending, void **context)
{
   return InitOnceBeginInitialize(reinterpret_cast<PINIT_ONCE>(once), flags, pending, context);
}

extern "C" int __stdcall
__std_init_once_complete_clr(void *once, unsigned long flags, void *context)
{
   return InitOnceComplete(reinterpret_cast<PINIT_ONCE>(once), flags, context);
}

extern "C" [[noreturn]] void __cdecl
__std_init_once_link_alternate_names_and_abort(void)
{
   abort();
}

/* MSVC std::shared_mutex (_Smtx_*) directly backed by Win32 SRWLOCK */
extern "C" void __cdecl _Smtx_lock_exclusive(void *smtx)
{
   AcquireSRWLockExclusive(reinterpret_cast<PSRWLOCK>(smtx));
}
extern "C" void __cdecl _Smtx_lock_shared(void *smtx)
{
   AcquireSRWLockShared(reinterpret_cast<PSRWLOCK>(smtx));
}
extern "C" void __cdecl _Smtx_unlock_exclusive(void *smtx)
{
   ReleaseSRWLockExclusive(reinterpret_cast<PSRWLOCK>(smtx));
}
extern "C" void __cdecl _Smtx_unlock_shared(void *smtx)
{
   ReleaseSRWLockShared(reinterpret_cast<PSRWLOCK>(smtx));
}

/* MSVC std::condition_variable (_Cnd_*) directly backed by Win32 CONDITION_VARIABLE */
extern "C" int __cdecl _Cnd_wait(void *cond, void *mtx)
{
   /* mali_vcrt.cpp stores a CRITICAL_SECTION inside _Mtx_t (opaque 80-byte buffer) */
   SleepConditionVariableCS(reinterpret_cast<PCONDITION_VARIABLE>(cond),
                            reinterpret_cast<PCRITICAL_SECTION>(mtx), INFINITE);
   return 0;
}
extern "C" int __cdecl _Cnd_signal(void *cond)
{
   WakeConditionVariable(reinterpret_cast<PCONDITION_VARIABLE>(cond));
   return 0;
}
extern "C" int __cdecl _Cnd_broadcast(void *cond)
{
   WakeAllConditionVariable(reinterpret_cast<PCONDITION_VARIABLE>(cond));
   return 0;
}
extern "C" void __cdecl _Cnd_register_at_thread_exit(void *c, void *m, int *p)
{
   (void)c; (void)m; (void)p;
}
extern "C" void __cdecl _Cnd_unregister_at_thread_exit(void *m) { (void)m; }
extern "C" void __cdecl _Cnd_do_broadcast_at_thread_exit(void) {}

/* MSVC std::thread / chrono helpers backed directly by Win32 APIs */
typedef struct { void *_Hnd; unsigned int _Id; } _Thrd_t_shim;
typedef struct { long long sec; long nsec; } _Xtime_shim;

extern "C" unsigned int __cdecl _Thrd_id(void) { return GetCurrentThreadId(); }
extern "C" int __cdecl _Thrd_join(_Thrd_t_shim thr, int *code)
{
   if (thr._Hnd) {
      WaitForSingleObject(thr._Hnd, INFINITE);
      DWORD ec = 0;
      if (code && GetExitCodeThread(thr._Hnd, &ec))
         *code = (int)ec;
      CloseHandle(thr._Hnd);
   }
   return 0;
}
extern "C" int __cdecl _Thrd_detach(_Thrd_t_shim thr)
{
   if (thr._Hnd)
      CloseHandle(thr._Hnd);
   return 0;
}
extern "C" void __cdecl _Thrd_sleep_for(unsigned long ms) { Sleep(ms); }
extern "C" long long __cdecl _Query_perf_counter(void)
{
   LARGE_INTEGER v = {0};
   QueryPerformanceCounter(&v);
   return v.QuadPart;
}
extern "C" long long __cdecl _Query_perf_frequency(void)
{
   LARGE_INTEGER v = {0};
   QueryPerformanceFrequency(&v);
   return v.QuadPart ? v.QuadPart : 10000000LL;
}
extern "C" long long __cdecl _Xtime_get_ticks(void)
{
   FILETIME ft;
   GetSystemTimeAsFileTime(&ft);
   ULARGE_INTEGER u;
   u.LowPart = ft.dwLowDateTime;
   u.HighPart = ft.dwHighDateTime;
   return (long long)(u.QuadPart - 116444736000000000ULL);
}

/* type_info compare (used by std::function / LLVM Any with /GR-) */
struct __std_type_info_data {
   const char *_UndecoratedName;
   const char _DecoratedName[1];
};

extern "C" int __cdecl
__std_type_info_compare(const __std_type_info_data *lhs,
                        const __std_type_info_data *rhs)
{
   if (lhs == rhs)
      return 0;
   return std::strcmp(lhs->_DecoratedName + 1, rhs->_DecoratedName + 1);
}

/* ExceptionPtr stubs (_HAS_EXCEPTIONS=0 build — never thrown) */
void __cdecl __ExceptionPtrCreate(void *p) noexcept { std::memset(p, 0, 2 * sizeof(void *)); }
void __cdecl __ExceptionPtrDestroy(void *p) noexcept { (void)p; }
void __cdecl __ExceptionPtrCopy(void *dst, const void *src) noexcept { std::memcpy(dst, src, 2 * sizeof(void *)); }
void __cdecl __ExceptionPtrAssign(void *dst, const void *src) noexcept { std::memcpy(dst, src, 2 * sizeof(void *)); }
bool __cdecl __ExceptionPtrToBool(const void *p) noexcept { return p && *reinterpret_cast<const uintptr_t *>(p) != 0; }
void __cdecl __ExceptionPtrCopyException(void *p, const void *e, const void *t) noexcept { (void)p; (void)e; (void)t; }
[[noreturn]] void __cdecl __ExceptionPtrRethrow(const void *p) { (void)p; abort(); }

/* Aligned nothrow operator new */
void *__cdecl operator new(std::size_t size, std::align_val_t al, const std::nothrow_t &) noexcept
{
   std::size_t align = static_cast<std::size_t>(al);
   if (align < sizeof(void *))
      align = sizeof(void *);
   return _aligned_malloc(size ? size : 1, align);
}

/* Out-of-line type_info ctor/dtor emits const type_info::`vftable' (??_7type_info@@6B@) */
class type_info {
public:
   type_info() noexcept;
   virtual ~type_info() noexcept;
   mutable __std_type_info_data _Data;
};
type_info::type_info() noexcept : _Data{nullptr, {0}} {}
type_info::~type_info() noexcept {}

/* C++11 std error traps & locale wchar/char16 stubs (_HAS_EXCEPTIONS=0) */
namespace std {
class _Locinfo;
class locale {
public:
   class _Locimp {
   private:
      static void __cdecl _Makewloc(const _Locinfo &, int, _Locimp *, const locale *);
      static void __cdecl _Makeushloc(const _Locinfo &, int, _Locimp *, const locale *);
   };
};
void __cdecl locale::_Locimp::_Makewloc(const _Locinfo &, int, _Locimp *, const locale *) {}
void __cdecl locale::_Locimp::_Makeushloc(const _Locinfo &, int, _Locimp *, const locale *) {}

[[noreturn]] void __cdecl _Xbad_alloc() { abort(); }
[[noreturn]] void __cdecl _Xbad_function_call() { abort(); }
[[noreturn]] void __cdecl _Xinvalid_argument(const char *) { abort(); }
[[noreturn]] void __cdecl _Xout_of_range(const char *) { abort(); }
[[noreturn]] void __cdecl _Xruntime_error(const char *) { abort(); }
namespace regex_constants { enum error_type : int; }
[[noreturn]] void __cdecl _Xregex_error(regex_constants::error_type) { abort(); }
}
