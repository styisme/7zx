/* 7zDec.c -- Decoding from 7z folder
: Igor Pavlov : Public domain */

#include "Precomp.h"

#include <string.h>

/* #define Z7_PPMD_SUPPORT */

#include "7z.h"
#include "7zCrc.h"

#include "Bcj2.h"
#include "Bra.h"
#include "CpuArch.h"
#include "Delta.h"
#include "LzmaDec.h"
#include "Lzma2Dec.h"
#ifdef Z7_PPMD_SUPPORT
#include "Ppmd7.h"
#endif

#define k_Copy 0
#ifndef Z7_NO_METHOD_LZMA2
#define k_LZMA2 0x21
#endif
#define k_LZMA  0x30101
#define k_BCJ2  0x303011B
/* 7zx patch: 7zAES is decoded by src/aes7z.c (AES-256-CBC + SHA-256 KDF) */
#define k_7ZAES 0x6F10701
int  zx7z_aes_decode(const Byte *props, unsigned propsSize, Byte *data, size_t size);

#if !defined(Z7_NO_METHODS_FILTERS)
#define Z7_USE_BRANCH_FILTER
#endif

#if !defined(Z7_NO_METHODS_FILTERS) || \
     defined(Z7_USE_NATIVE_BRANCH_FILTER) && defined(MY_CPU_ARM64)
#define Z7_USE_FILTER_ARM64
#ifndef Z7_USE_BRANCH_FILTER
#define Z7_USE_BRANCH_FILTER
#endif
#define k_ARM64 0xa
#endif

#if !defined(Z7_NO_METHODS_FILTERS) || \
     defined(Z7_USE_NATIVE_BRANCH_FILTER) && defined(MY_CPU_ARMT)
#define Z7_USE_FILTER_ARMT
#ifndef Z7_USE_BRANCH_FILTER
#define Z7_USE_BRANCH_FILTER
#endif
#define k_ARMT  0x3030701
#endif

#ifndef Z7_NO_METHODS_FILTERS
#define k_Delta 3
#define k_RISCV 0xb
#define k_BCJ   0x3030103
#define k_PPC   0x3030205
#define k_IA64  0x3030401
#define k_ARM   0x3030501
#define k_SPARC 0x3030805
#endif

#ifdef Z7_PPMD_SUPPORT

#define k_PPMD 0x30401

typedef struct
{
  IByteIn vt;
  const Byte *cur;
  const Byte *end;
  const Byte *begin;
  UInt64 processed;
  BoolInt extra;
  SRes res;
  ILookInStreamPtr inStream;
} CByteInToLook;

static Byte ReadByte(IByteInPtr pp)
{
  Z7_CONTAINER_FROM_VTBL_TO_DECL_VAR_pp_vt_p(CByteInToLook)
  if (p->cur != p->end)
    return *p->cur++;
  if (p->res == SZ_OK)
  {
    size_t size = (size_t)(p->cur - p->begin);
    p->processed += size;
    p->res = ILookInStream_Skip(p->inStream, size);
    size = (1 << 25);
    p->res = ILookInStream_Look(p->inStream, (const void **)&p->begin, &size);
    p->cur = p->begin;
    p->end = p->begin + size;
    if (size != 0)
      return *p->cur++;
  }
  p->extra = True;
  return 0;
}

static SRes SzDecodePpmd(const Byte *props, unsigned propsSize, UInt64 inSize, ILookInStreamPtr inStream,
    Byte *outBuffer, SizeT outSize, ISzAllocPtr allocMain)
{
  CPpmd7 *ppmd;
  SRes res;
  unsigned order;
  UInt32 memSize;

  if (propsSize != 5)
    return SZ_ERROR_UNSUPPORTED;
  order = props[0];
  memSize = GetUi32(props + 1);
  if (order < PPMD7_MIN_ORDER ||
      order > PPMD7_MAX_ORDER ||
      memSize < PPMD7_MIN_MEM_SIZE ||
      memSize > PPMD7_MAX_MEM_SIZE)
    return SZ_ERROR_UNSUPPORTED;
  if ((ppmd = (CPpmd7 *)ISzAlloc_Alloc(allocMain, sizeof(CPpmd7))) == NULL)
    return SZ_ERROR_MEM;
  Ppmd7_Construct(ppmd);
  res = SZ_ERROR_MEM;
  if (Ppmd7_Alloc(ppmd, memSize, allocMain))
  {
    CByteInToLook s;
    s.vt.Read = ReadByte;
    s.inStream = inStream;
    s.begin = s.end = s.cur = NULL;
    s.extra = False;
    s.res = SZ_OK;
    s.processed = 0;

    Ppmd7_Init(ppmd, order);
    ppmd->rc.dec.Stream = &s.vt;
    res = SZ_ERROR_DATA;
    if (Ppmd7z_RangeDec_Init(&ppmd->rc.dec) && !s.extra)
    {
      Byte *buf = outBuffer;
      const Byte *lim = buf + outSize;
      for (; buf != lim; buf++)
      {
        int sym = Ppmd7z_DecodeSymbol(ppmd);
        if (s.extra || sym < 0)
          break;
        *buf = (Byte)sym;
      }
      if (buf == lim)
        if (Ppmd7z_RangeDec_IsFinishedOK(&ppmd->rc.dec)
            // || (Ppmd7z_DecodeSymbol(&ppmd) == PPMD7_SYM_END && Ppmd7z_RangeDec_IsFinishedOK(&ppmd.rc.dec))
            )
          res = SZ_OK;
    }
    if (s.extra)
      res = (s.res != SZ_OK ? s.res : SZ_ERROR_DATA);
    else if (s.processed + (size_t)(s.cur - s.begin) != inSize)
      res = SZ_ERROR_DATA;
    Ppmd7_Free(ppmd, allocMain);
  }
  ISzAlloc_Free(allocMain, ppmd);
  return res;
}

#endif


static SRes SzDecodeLzma(const Byte *props, unsigned propsSize, UInt64 inSize, ILookInStreamPtr inStream,
    Byte *outBuffer, SizeT outSize, ISzAllocPtr allocMain)
{
  CLzmaDec state;
  SRes res = SZ_OK;

  LzmaDec_CONSTRUCT(&state)
  RINOK(LzmaDec_AllocateProbs(&state, props, propsSize, allocMain))
  state.dic = outBuffer;
  state.dicBufSize = outSize;
  LzmaDec_Init(&state);

  for (;;)
  {
    const void *inBuf = NULL;
    size_t lookahead = (1 << 18);
    if (lookahead > inSize)
      lookahead = (size_t)inSize;
    res = ILookInStream_Look(inStream, &inBuf, &lookahead);
    if (res != SZ_OK)
      break;

    {
      SizeT inProcessed = (SizeT)lookahead, dicPos = state.dicPos;
      ELzmaStatus status;
      res = LzmaDec_DecodeToDic(&state, outSize, (const Byte *)inBuf, &inProcessed, LZMA_FINISH_END, &status);
      lookahead -= inProcessed;
      inSize -= inProcessed;
      if (res != SZ_OK)
        break;

      if (status == LZMA_STATUS_FINISHED_WITH_MARK)
      {
        if (outSize != state.dicPos || inSize != 0)
          res = SZ_ERROR_DATA;
        break;
      }

      if (outSize == state.dicPos && inSize == 0 && status == LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK)
        break;

      if (inProcessed == 0 && dicPos == state.dicPos)
      {
        res = SZ_ERROR_DATA;
        break;
      }

      res = ILookInStream_Skip(inStream, inProcessed);
      if (res != SZ_OK)
        break;
    }
  }

  LzmaDec_FreeProbs(&state, allocMain);
  return res;
}


#ifndef Z7_NO_METHOD_LZMA2

static SRes SzDecodeLzma2(const Byte *props, unsigned propsSize, UInt64 inSize, ILookInStreamPtr inStream,
    Byte *outBuffer, SizeT outSize, ISzAllocPtr allocMain)
{
  CLzma2Dec state;
  SRes res = SZ_OK;

  Lzma2Dec_CONSTRUCT(&state)
  if (propsSize != 1)
    return SZ_ERROR_DATA;
  RINOK(Lzma2Dec_AllocateProbs(&state, props[0], allocMain))
  state.decoder.dic = outBuffer;
  state.decoder.dicBufSize = outSize;
  Lzma2Dec_Init(&state);

  for (;;)
  {
    const void *inBuf = NULL;
    size_t lookahead = (1 << 18);
    if (lookahead > inSize)
      lookahead = (size_t)inSize;
    res = ILookInStream_Look(inStream, &inBuf, &lookahead);
    if (res != SZ_OK)
      break;

    {
      SizeT inProcessed = (SizeT)lookahead, dicPos = state.decoder.dicPos;
      ELzmaStatus status;
      res = Lzma2Dec_DecodeToDic(&state, outSize, (const Byte *)inBuf, &inProcessed, LZMA_FINISH_END, &status);
      lookahead -= inProcessed;
      inSize -= inProcessed;
      if (res != SZ_OK)
        break;

      if (status == LZMA_STATUS_FINISHED_WITH_MARK)
      {
        if (outSize != state.decoder.dicPos || inSize != 0)
          res = SZ_ERROR_DATA;
        break;
      }

      if (inProcessed == 0 && dicPos == state.decoder.dicPos)
      {
        res = SZ_ERROR_DATA;
        break;
      }

      res = ILookInStream_Skip(inStream, inProcessed);
      if (res != SZ_OK)
        break;
    }
  }

  Lzma2Dec_FreeProbs(&state, allocMain);
  return res;
}

#endif


static SRes SzDecodeCopy(UInt64 inSize, ILookInStreamPtr inStream, Byte *outBuffer)
{
  while (inSize > 0)
  {
    const void *inBuf;
    size_t curSize = (1 << 18);
    if (curSize > inSize)
      curSize = (size_t)inSize;
    RINOK(ILookInStream_Look(inStream, &inBuf, &curSize))
    if (curSize == 0)
      return SZ_ERROR_INPUT_EOF;
    memcpy(outBuffer, inBuf, curSize);
    outBuffer += curSize;
    inSize -= curSize;
    RINOK(ILookInStream_Skip(inStream, curSize))
  }
  return SZ_OK;
}

static BoolInt IS_MAIN_METHOD(UInt32 m)
{
  switch (m)
  {
    case k_Copy:
    case k_7ZAES:         /* 7zx patch */
    case k_LZMA:
  #ifndef Z7_NO_METHOD_LZMA2
    case k_LZMA2:
  #endif
  #ifdef Z7_PPMD_SUPPORT
    case k_PPMD:
  #endif
      return True;
    default:
      return False;
  }
}

static BoolInt IS_SUPPORTED_CODER(const CSzCoderInfo *c)
{
  return
      c->NumStreams == 1
      /* && c->MethodID <= (UInt32)0xFFFFFFFF */
      && IS_MAIN_METHOD((UInt32)c->MethodID);
}

#define IS_BCJ2(c) ((c)->MethodID == k_BCJ2 && (c)->NumStreams == 4)

static SRes CheckSupportedFolder(const CSzFolder *f)
{
  if (f->NumCoders < 1 || f->NumCoders > 4)
    return SZ_ERROR_UNSUPPORTED;
  if (!IS_SUPPORTED_CODER(&f->Coders[0]))
    return SZ_ERROR_UNSUPPORTED;
  if (f->NumCoders == 1)
  {
    if (f->NumPackStreams != 1 || f->PackStreams[0] != 0 || f->NumBonds != 0)
      return SZ_ERROR_UNSUPPORTED;
    return SZ_OK;
  }
  
  
  #if defined(Z7_USE_BRANCH_FILTER)

  if (f->NumCoders == 2)
  {
    const CSzCoderInfo *c = &f->Coders[1];
    if (
        /* c->MethodID > (UInt32)0xFFFFFFFF || */
        c->NumStreams != 1
        || f->NumPackStreams != 1
        || f->PackStreams[0] != 0
        || f->NumBonds != 1
        || f->Bonds[0].InIndex != 1
        || f->Bonds[0].OutIndex != 0)
      return SZ_ERROR_UNSUPPORTED;
    switch ((UInt32)c->MethodID)
    {
    #if !defined(Z7_NO_METHODS_FILTERS)
      case k_Delta:
      case k_BCJ:
      case k_PPC:
      case k_IA64:
      case k_SPARC:
      case k_ARM:
      case k_RISCV:
    #endif
    #ifdef Z7_USE_FILTER_ARM64
      case k_ARM64:
    #endif
    #ifdef Z7_USE_FILTER_ARMT
      case k_ARMT:
    #endif
        break;
      default:
        return SZ_ERROR_UNSUPPORTED;
    }
    return SZ_OK;
  }

  #endif

  
  if (f->NumCoders == 4)
  {
    if (!IS_SUPPORTED_CODER(&f->Coders[1])
        || !IS_SUPPORTED_CODER(&f->Coders[2])
        || !IS_BCJ2(&f->Coders[3]))
      return SZ_ERROR_UNSUPPORTED;
    if (f->NumPackStreams != 4
        || f->PackStreams[0] != 2
        || f->PackStreams[1] != 6
        || f->PackStreams[2] != 1
        || f->PackStreams[3] != 0
        || f->NumBonds != 3
        || f->Bonds[0].InIndex != 5 || f->Bonds[0].OutIndex != 0
        || f->Bonds[1].InIndex != 4 || f->Bonds[1].OutIndex != 1
        || f->Bonds[2].InIndex != 3 || f->Bonds[2].OutIndex != 2)
      return SZ_ERROR_UNSUPPORTED;
    return SZ_OK;
  }
  
  return SZ_ERROR_UNSUPPORTED;
}







/* 7zx patch: tiny ILookInStream over a memory block (used by 7zAES) */
typedef struct
{
  ILookInStream vt;
  Byte *data;
  size_t size;
  size_t pos;
} C7zxMemStream;

static SRes Z7_FASTCALL ZxMem_Look(ILookInStreamPtr pp, const void **buf, size_t *size)
{
  C7zxMemStream *p = (C7zxMemStream *)(void *)pp;
  size_t rem = p->size - p->pos;
  if (*size > rem) *size = rem;
  *buf = p->data + p->pos;
  return SZ_OK;
}

static SRes Z7_FASTCALL ZxMem_Skip(ILookInStreamPtr pp, size_t offset)
{
  C7zxMemStream *p = (C7zxMemStream *)(void *)pp;
  if (offset > p->size - p->pos) return SZ_ERROR_READ;
  p->pos += offset;
  return SZ_OK;
}

static SRes Z7_FASTCALL ZxMem_Read(ILookInStreamPtr pp, void *buf, size_t *size)
{
  C7zxMemStream *p = (C7zxMemStream *)(void *)pp;
  size_t rem = p->size - p->pos;
  size_t n = *size < rem ? *size : rem;
  memcpy(buf, p->data + p->pos, n);
  p->pos += n;
  *size = n;
  return SZ_OK;
}

static SRes Z7_FASTCALL ZxMem_Seek(ILookInStreamPtr pp, Int64 *pos, ESzSeek origin)
{
  C7zxMemStream *p = (C7zxMemStream *)(void *)pp;
  Int64 base = origin == SZ_SEEK_SET ? 0 : (origin == SZ_SEEK_CUR ? (Int64)p->pos : (Int64)p->size);
  Int64 np = base + *pos;
  if (np < 0 || (UInt64)np > (UInt64)p->size) return SZ_ERROR_READ;
  p->pos = (size_t)np;
  *pos = np;
  return SZ_OK;
}

static void ZxMem_Init(C7zxMemStream *p, Byte *data, size_t size)
{
  p->vt.Look = ZxMem_Look;
  p->vt.Skip = ZxMem_Skip;
  p->vt.Read = ZxMem_Read;
  p->vt.Seek = ZxMem_Seek;
  p->data = data;
  p->size = size;
  p->pos = 0;
}

static SRes SzFolder_Decode2(const CSzFolder *folder,
    const Byte *propsData,
    const UInt64 *unpackSizes,
    const UInt64 *packPositions,
    ILookInStreamPtr inStream, UInt64 startPos,
    Byte *outBuffer, SizeT outSize, ISzAllocPtr allocMain,
    Byte *tempBuf[])
{
  UInt32 ci;
  SizeT tempSizes[3] = { 0, 0, 0};
  SizeT tempSize3 = 0;
  Byte *tempBuf3 = 0;

  /* 7zx patch: the C SDK has no 7zAES coder. Decrypt the single packed
     stream into memory first, then run the remaining chain from there. */
  if (folder->NumCoders >= 2 && folder->NumCoders <= 3
      && folder->Coders[0].MethodID == k_7ZAES
      && folder->NumPackStreams == 1
      && folder->PackStreams[0] == 0)
  {
    const UInt64 packSize64 = packPositions[1] - packPositions[0];
    const SizeT packSize = (SizeT)packSize64;
    /* 7-Zip encrypts whole 16-byte blocks only; it pads the last block and
       truncates the coder output to unpackSizes[0]. */
    const UInt64 aesOut64 = unpackSizes[0];
    const SizeT aesOut = (SizeT)aesOut64;
    SizeT aesCipher = (SizeT)(packSize64 & ~(UInt64)15);
    Byte *packBuf;
    SRes res;

    if (packSize != packSize64 || aesOut != aesOut64 || aesOut64 > packSize64)
      return SZ_ERROR_MEM;
    packBuf = (Byte *)ISzAlloc_Alloc(allocMain, packSize ? packSize : 1);
    if (!packBuf)
      return SZ_ERROR_MEM;

    res = LookInStream_SeekTo(inStream, startPos + packPositions[0]);
    if (res == SZ_OK)
      res = SzDecodeCopy(packSize64, inStream, packBuf);
    if (res == SZ_OK && !zx7z_aes_decode(propsData + folder->Coders[0].PropsOffset,
                                          folder->Coders[0].PropsSize, packBuf, aesCipher))
      res = SZ_ERROR_UNSUPPORTED;
    if (res == SZ_OK)
    {
      CSzFolder f1;
      C7zxMemStream ms;
      UInt64 packPos1[2];
      f1 = *folder;
      f1.NumCoders = folder->NumCoders - 1;
      f1.NumPackStreams = 1;
      f1.UnpackStream = 0;
      f1.PackStreams[0] = 0;
      f1.Coders[0] = folder->Coders[1];
      if (f1.NumCoders == 2)
      {
        f1.NumBonds = 1;
        f1.Bonds[0].InIndex = 1;
        f1.Bonds[0].OutIndex = 0;
        f1.Coders[1] = folder->Coders[2];
      }
      else
        f1.NumBonds = 0;
      ZxMem_Init(&ms, packBuf, aesOut);
      packPos1[0] = 0;
      packPos1[1] = aesOut64;
      res = SzFolder_Decode2(&f1, propsData, unpackSizes + 1, packPos1,
                             &ms.vt, 0, outBuffer, outSize, allocMain, tempBuf);
    }
    ISzAlloc_Free(allocMain, packBuf);
    return res;
  }

  /* 7zx patch: BCJ2 folders.
     7-Zip 26 writes a BCJ2 chain as either
       [BCJ2]                       4 packed streams, nothing compressed, or
       [LZMA / LZMA2 / Copy, BCJ2]  main stream compressed, 3 raw streams.
     The stock C SDK only accepts the old 4-coder (3 x LZMA + BCJ2) layout that
     is handled further down, so decode the two modern shapes here: run the
     main coder through the normal single-coder path, copy the three raw
     streams, then let Bcj2Dec put the file back together. */
  if (folder->NumCoders >= 1 && folder->NumCoders <= 2
      && folder->Coders[folder->NumCoders - 1].MethodID == k_BCJ2
      && folder->NumPackStreams == 4)
  {
    const UInt32 nMain = folder->NumCoders - 1;
    UInt32 inBase = 0, ci, k;
    Byte *buf[4];
    SizeT bufSize[4];
    SRes res = SZ_OK;

    for (ci = 0; ci < nMain; ci++)
      inBase += folder->Coders[ci].NumStreams;

    for (k = 0; k < 4; k++) { buf[k] = 0; bufSize[k] = 0; }

    for (k = 0; k < 4; k++)
    {
      const UInt32 stream = inBase + k;
      UInt32 bond;
      int isBonded = 0;

      for (bond = 0; bond < folder->NumBonds; bond++)
        if (folder->Bonds[bond].InIndex == stream) { isBonded = 1; break; }

      if (isBonded)
      {
        const UInt32 producer = folder->Bonds[bond].OutIndex;
        const UInt64 sz64 = unpackSizes[producer];
        CSzFolder f1;
        UInt64 packPos1[2];
        UInt32 pMain = 0;

        if (producer >= nMain || sz64 > (UInt64)((SizeT)-1))
        { res = SZ_ERROR_UNSUPPORTED; break; }
        bufSize[k] = (SizeT)sz64;
        buf[k] = (Byte *)ISzAlloc_Alloc(allocMain, bufSize[k] ? bufSize[k] : 1);
        if (!buf[k]) { res = SZ_ERROR_MEM; break; }
        {
          /* the producer's first input stream is fed by a pack stream */
          UInt32 want = 0, q;
          for (q = 0; q < producer; q++) want += folder->Coders[q].NumStreams;
          for (pMain = 0; pMain < folder->NumPackStreams; pMain++)
            if (folder->PackStreams[pMain] == want) break;
        }
        if (pMain >= folder->NumPackStreams) { res = SZ_ERROR_UNSUPPORTED; break; }
        f1 = *folder;
        f1.NumCoders = 1;
        f1.NumBonds = 0;
        f1.NumPackStreams = 1;
        f1.PackStreams[0] = 0;
        f1.UnpackStream = 0;
        f1.Coders[0] = folder->Coders[producer];
        packPos1[0] = packPositions[pMain];
        packPos1[1] = packPositions[pMain + 1];
        res = SzFolder_Decode2(&f1, propsData, unpackSizes + producer, packPos1,
                               inStream, startPos, buf[k], bufSize[k], allocMain, tempBuf);
        if (res != SZ_OK) break;
      }
      else
      {
        UInt32 pRaw = 0;
        UInt64 off, sz64;
        while (pRaw < folder->NumPackStreams && folder->PackStreams[pRaw] != stream)
          pRaw++;
        if (pRaw >= folder->NumPackStreams) { res = SZ_ERROR_UNSUPPORTED; break; }
        off = packPositions[pRaw];
        sz64 = packPositions[pRaw + 1] - off;
        if (sz64 > (UInt64)((SizeT)-1)) { res = SZ_ERROR_MEM; break; }
        bufSize[k] = (SizeT)sz64;
        buf[k] = (Byte *)ISzAlloc_Alloc(allocMain, bufSize[k] ? bufSize[k] : 1);
        if (!buf[k]) { res = SZ_ERROR_MEM; break; }
        res = LookInStream_SeekTo(inStream, startPos + off);
        if (res == SZ_OK) res = SzDecodeCopy(sz64, inStream, buf[k]);
        if (res != SZ_OK) break;
      }
    }

    if (res == SZ_OK && (bufSize[1] & 3) != 0)
      res = SZ_ERROR_DATA;             /* call stream: 4 byte aligned */

    if (res == SZ_OK)
    {
      CBcj2Dec p;
      p.bufs[0] = buf[0]; p.lims[0] = buf[0] + bufSize[0];
      p.bufs[1] = buf[1]; p.lims[1] = buf[1] + bufSize[1];
      p.bufs[2] = buf[2]; p.lims[2] = buf[2] + bufSize[2];
      p.bufs[3] = buf[3]; p.lims[3] = buf[3] + bufSize[3];
      p.dest = outBuffer;
      p.destLim = outBuffer + outSize;
      Bcj2Dec_Init(&p);
      res = Bcj2Dec_Decode(&p);
      if (res == SZ_OK)
      {
        unsigned i;
        for (i = 0; i < 4; i++)
          if (p.bufs[i] != p.lims[i]) { res = SZ_ERROR_DATA; break; }
        if (res == SZ_OK && (p.dest != p.destLim || !Bcj2Dec_IsMaybeFinished(&p)))
          res = SZ_ERROR_DATA;
      }
    }

    for (k = 0; k < 4; k++)
      if (buf[k]) ISzAlloc_Free(allocMain, buf[k]);
    return res;
  }

  RINOK(CheckSupportedFolder(folder))

  for (ci = 0; ci < folder->NumCoders; ci++)
  {
    const CSzCoderInfo *coder = &folder->Coders[ci];

    if (IS_MAIN_METHOD((UInt32)coder->MethodID))
    {
      UInt32 si = 0;
      UInt64 offset;
      UInt64 inSize;
      Byte *outBufCur = outBuffer;
      SizeT outSizeCur = outSize;
      if (folder->NumCoders == 4)
      {
        const UInt32 indices[] = { 3, 2, 0 };
        const UInt64 unpackSize = unpackSizes[ci];
        si = indices[ci];
        if (ci < 2)
        {
          Byte *temp;
          outSizeCur = (SizeT)unpackSize;
          if (outSizeCur != unpackSize)
            return SZ_ERROR_MEM;
          temp = (Byte *)ISzAlloc_Alloc(allocMain, outSizeCur);
          if (!temp && outSizeCur != 0)
            return SZ_ERROR_MEM;
          outBufCur = tempBuf[1 - ci] = temp;
          tempSizes[1 - ci] = outSizeCur;
        }
        else if (ci == 2)
        {
          if (unpackSize > outSize) /* check it */
            return SZ_ERROR_PARAM;
          tempBuf3 = outBufCur = outBuffer + (outSize - (size_t)unpackSize);
          tempSize3 = outSizeCur = (SizeT)unpackSize;
        }
        else
          return SZ_ERROR_UNSUPPORTED;
      }
      offset = packPositions[si];
      inSize = packPositions[(size_t)si + 1] - offset;
      RINOK(LookInStream_SeekTo(inStream, startPos + offset))

      if (coder->MethodID == k_Copy)
      {
        if (inSize != outSizeCur) /* check it */
          return SZ_ERROR_DATA;
        RINOK(SzDecodeCopy(inSize, inStream, outBufCur))
      }
      else if (coder->MethodID == k_7ZAES)   /* 7zx patch */
      {
        if (inSize != outSizeCur)
          return SZ_ERROR_DATA;
        RINOK(SzDecodeCopy(inSize, inStream, outBufCur))
        if (!zx7z_aes_decode(propsData + coder->PropsOffset, coder->PropsSize,
                             outBufCur, (size_t)inSize))
          return SZ_ERROR_UNSUPPORTED;
      }
      else if (coder->MethodID == k_LZMA)
      {
        RINOK(SzDecodeLzma(propsData + coder->PropsOffset, coder->PropsSize, inSize, inStream, outBufCur, outSizeCur, allocMain))
      }
    #ifndef Z7_NO_METHOD_LZMA2
      else if (coder->MethodID == k_LZMA2)
      {
        RINOK(SzDecodeLzma2(propsData + coder->PropsOffset, coder->PropsSize, inSize, inStream, outBufCur, outSizeCur, allocMain))
      }
    #endif
    #ifdef Z7_PPMD_SUPPORT
      else if (coder->MethodID == k_PPMD)
      {
        RINOK(SzDecodePpmd(propsData + coder->PropsOffset, coder->PropsSize, inSize, inStream, outBufCur, outSizeCur, allocMain))
      }
    #endif
      else
        return SZ_ERROR_UNSUPPORTED;
    }
    else if (coder->MethodID == k_BCJ2)
    {
      const UInt64 offset = packPositions[1];
      const UInt64 s3Size = packPositions[2] - offset;
      
      if (ci != 3)
        return SZ_ERROR_UNSUPPORTED;
      
      tempSizes[2] = (SizeT)s3Size;
      if (tempSizes[2] != s3Size)
        return SZ_ERROR_MEM;
      tempBuf[2] = (Byte *)ISzAlloc_Alloc(allocMain, tempSizes[2]);
      if (!tempBuf[2] && tempSizes[2] != 0)
        return SZ_ERROR_MEM;
      
      RINOK(LookInStream_SeekTo(inStream, startPos + offset))
      RINOK(SzDecodeCopy(s3Size, inStream, tempBuf[2]))

      if ((tempSizes[0] & 3) != 0 ||
          (tempSizes[1] & 3) != 0 ||
          tempSize3 + tempSizes[0] + tempSizes[1] != outSize)
        return SZ_ERROR_DATA;

      {
        CBcj2Dec p;
        
        p.bufs[0] = tempBuf3;   p.lims[0] = tempBuf3 + tempSize3;
        p.bufs[1] = tempBuf[0]; p.lims[1] = tempBuf[0] + tempSizes[0];
        p.bufs[2] = tempBuf[1]; p.lims[2] = tempBuf[1] + tempSizes[1];
        p.bufs[3] = tempBuf[2]; p.lims[3] = tempBuf[2] + tempSizes[2];
        
        p.dest = outBuffer;
        p.destLim = outBuffer + outSize;
        
        Bcj2Dec_Init(&p);
        RINOK(Bcj2Dec_Decode(&p))

        {
          unsigned i;
          for (i = 0; i < 4; i++)
            if (p.bufs[i] != p.lims[i])
              return SZ_ERROR_DATA;
          if (p.dest != p.destLim || !Bcj2Dec_IsMaybeFinished(&p))
            return SZ_ERROR_DATA;
        }
      }
    }
#if defined(Z7_USE_BRANCH_FILTER)
    else if (ci == 1)
    {
#if !defined(Z7_NO_METHODS_FILTERS)
      if (coder->MethodID == k_Delta)
      {
        if (coder->PropsSize != 1)
          return SZ_ERROR_UNSUPPORTED;
        {
          Byte state[DELTA_STATE_SIZE];
          Delta_Init(state);
          Delta_Decode(state, (unsigned)(propsData[coder->PropsOffset]) + 1, outBuffer, outSize);
        }
        continue;
      }
#endif
     
#ifdef Z7_USE_FILTER_ARM64
      if (coder->MethodID == k_ARM64)
      {
        UInt32 pc = 0;
        if (coder->PropsSize == 4)
        {
          pc = GetUi32(propsData + coder->PropsOffset);
          if (pc & 3)
            return SZ_ERROR_UNSUPPORTED;
        }
        else if (coder->PropsSize != 0)
          return SZ_ERROR_UNSUPPORTED;
        z7_BranchConv_ARM64_Dec(outBuffer, outSize, pc);
        continue;
      }
#endif

#if !defined(Z7_NO_METHODS_FILTERS)
      if (coder->MethodID == k_RISCV)
      {
        UInt32 pc = 0;
        if (coder->PropsSize == 4)
        {
          pc = GetUi32(propsData + coder->PropsOffset);
          if (pc & 1)
            return SZ_ERROR_UNSUPPORTED;
        }
        else if (coder->PropsSize != 0)
          return SZ_ERROR_UNSUPPORTED;
        z7_BranchConv_RISCV_Dec(outBuffer, outSize, pc);
        continue;
      }
#endif
      
#if !defined(Z7_NO_METHODS_FILTERS) || defined(Z7_USE_FILTER_ARMT)
      {
        if (coder->PropsSize != 0)
          return SZ_ERROR_UNSUPPORTED;
       #define CASE_BRA_CONV(isa) case k_ ## isa: Z7_BRANCH_CONV_DEC(isa)(outBuffer, outSize, 0); break; // pc = 0;
        switch (coder->MethodID)
        {
         #if !defined(Z7_NO_METHODS_FILTERS)
          case k_BCJ:
          {
            UInt32 state = Z7_BRANCH_CONV_ST_X86_STATE_INIT_VAL;
            z7_BranchConvSt_X86_Dec(outBuffer, outSize, 0, &state); // pc = 0
            break;
          }
          case k_PPC: Z7_BRANCH_CONV_DEC_2(BranchConv_PPC)(outBuffer, outSize, 0); break; // pc = 0;
          // CASE_BRA_CONV(PPC)
          CASE_BRA_CONV(IA64)
          CASE_BRA_CONV(SPARC)
          CASE_BRA_CONV(ARM)
         #endif
         #if !defined(Z7_NO_METHODS_FILTERS) || defined(Z7_USE_FILTER_ARMT)
          CASE_BRA_CONV(ARMT)
         #endif
          default:
            return SZ_ERROR_UNSUPPORTED;
        }
        continue;
      }
#endif
    } // (c == 1)
#endif // Z7_USE_BRANCH_FILTER
    else
      return SZ_ERROR_UNSUPPORTED;
  }

  return SZ_OK;
}


SRes SzAr_DecodeFolder(const CSzAr *p, UInt32 folderIndex,
    ILookInStreamPtr inStream, UInt64 startPos,
    Byte *outBuffer, size_t outSize,
    ISzAllocPtr allocMain)
{
  SRes res;
  CSzFolder folder;
  CSzData sd;
  
  const Byte *data = p->CodersData + p->FoCodersOffsets[folderIndex];
  sd.Data = data;
  sd.Size = p->FoCodersOffsets[(size_t)folderIndex + 1] - p->FoCodersOffsets[folderIndex];
  
  res = SzGetNextFolderItem(&folder, &sd);
  
  if (res != SZ_OK)
    return res;

  if (sd.Size != 0
      || folder.UnpackStream != p->FoToMainUnpackSizeIndex[folderIndex]
      || outSize != SzAr_GetFolderUnpackSize(p, folderIndex))
    return SZ_ERROR_FAIL;
  {
    unsigned i;
    Byte *tempBuf[3] = { 0, 0, 0};

    res = SzFolder_Decode2(&folder, data,
        &p->CoderUnpackSizes[p->FoToCoderUnpackSizes[folderIndex]],
        p->PackPositions + p->FoStartPackStreamIndex[folderIndex],
        inStream, startPos,
        outBuffer, (SizeT)outSize, allocMain, tempBuf);
    
    for (i = 0; i < 3; i++)
      ISzAlloc_Free(allocMain, tempBuf[i]);

    if (res == SZ_OK)
      if (SzBitWithVals_Check(&p->FolderCRCs, folderIndex))
        if (CrcCalc(outBuffer, outSize) != p->FolderCRCs.Vals[folderIndex])
          res = SZ_ERROR_CRC;

    return res;
  }
}
