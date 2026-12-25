/* aligned.c -- AlignOffsetAlloc back end for the LZMA SDK's xz decoder
 *
 * The SDK ships this in Alloc.c, which is built on malloc/free; the Windows
 * build has no CRT, so the same vtable is provided here on top of zx_alloc().
 */
#include "z7x.h"
#include "../third_party/lzma-sdk/C/Alloc.h"

static void *Align_Alloc(ISzAllocPtr p, size_t size)
{
  CAlignOffsetAlloc *a = (CAlignOffsetAlloc *)(void *)p;
  size_t align = (size_t)1 << a->numAlignBits;
  U8 *base, *aligned;

  if (!size) return NULL;
  base = (U8 *)zx_alloc(size + align + sizeof(void *));
  if (!base) return NULL;
  aligned = base + sizeof(void *);
  aligned += (size_t)(0 - (size_t)aligned) & (align - 1);
  ((void **)aligned)[-1] = base;
  return aligned;
}

static void Align_Free(ISzAllocPtr p, void *addr)
{
  (void)p;
  if (!addr) return;
  zx_free(((void **)addr)[-1]);
}

void AlignOffsetAlloc_CreateVTable(CAlignOffsetAlloc *p)
{
  p->vt.Alloc = Align_Alloc;
  p->vt.Free = Align_Free;
}
