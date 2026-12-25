/* win9x_compat.c -- keep the PE import table compatible with Windows 95/98/ME.
 *
 * The official LZMA SDK (CpuArch.c) calls IsProcessorFeaturePresent() from
 * KERNEL32.  That API first shipped in Windows 2000; on Windows 95/98/ME the
 * loader aborts the process before main() with
 *     "The 7ZX.EXE file is linked to missing export KERNEL32.DLL:IsProcessorFeaturePresent".
 *
 * This build is pure C (-march=i386, no optimized assembly), so the SDK only
 * uses the API to probe AVX/XSAVE support -- a code path that never runs here.
 * Providing our own definition keeps the symbol out of the import table.
 */
#include <windows.h>

BOOL WINAPI IsProcessorFeaturePresent(DWORD feature)
{
  (void)feature;
  return 0;
}

/* i386 has no libatomic here, and the mingw headers expand the Win32
 * Interlocked* intrinsics into these GCC builtins.  The SDK's multithreaded
 * coder needs real atomic increments, so provide them with one locked xadd.
 * A plain lock is safe on Windows 95 (single CPU) and correct on SMP NT. */
unsigned int __sync_add_and_fetch_4(volatile void *ptr, unsigned int val)
{
  unsigned int old;
  __asm__ __volatile__("lock; xaddl %0, %1"
                       : "=r"(old), "+m"(*(volatile unsigned int *)ptr)
                       : "0"(val)
                       : "memory");
  return old + val;
}

unsigned int __sync_sub_and_fetch_4(volatile void *ptr, unsigned int val)
{
  return __sync_add_and_fetch_4(ptr, -val);
}
