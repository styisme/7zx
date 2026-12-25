/* create.c -- 7z archive writer (coder chains: filter -> compressor)
 *
 * Supported chains, all 1-in/1-out coders so the layout stays simple:
 *   [Copy]                     store
 *   [LZMA]  [LZMA2] [PPMd]     compress
 *   [Delta|BCJ|ARM|ARMT|PPC|SPARC|IA64|ARM64] + [LZMA|LZMA2]   filter chain
 *
 * Method ids come from 7zDec.c (k_Copy/k_LZMA/...), the container layout from
 * 7zArcIn.c (SzGetNextFolderItem): NumBonds is implicitly NumCoders-1, a bond
 * is (InIndex = global in-stream, OutIndex = coder index that feeds it), and
 * NumPackStreams = NumInStreams - NumBonds.
 *
 * The encoder is the official LZMA SDK (LzmaEnc.c / Lzma2Enc.c), so the output
 * is byte-compatible with real 7-Zip archives.
 */
#include "z7x.h"

#include "LzmaEnc.h"
#include "Lzma2Enc.h"
#include "Bra.h"
#include "Delta.h"
#include "Ppmd7.h"
#include "Bcj2.h"

#define ZX_IO_BUF   (64 * 1024)
#define ZX_MAX_CODERS 3

enum {                          /* mirrors enum EIdEnum in 7zArcIn.c */
  k7zIdEnd = 0,
  k7zIdHeader,
  k7zIdArchiveProperties,
  k7zIdAdditionalStreamsInfo,
  k7zIdMainStreamsInfo,
  k7zIdFilesInfo,
  k7zIdPackInfo,
  k7zIdUnpackInfo,
  k7zIdSubStreamsInfo,
  k7zIdSize,
  k7zIdCRC,
  k7zIdFolder,
  k7zIdCodersUnpackSize,
  k7zIdNumUnpackStream,
  k7zIdEmptyStream,
  k7zIdEmptyFile,
  k7zIdAnti,
  k7zIdName,
  k7zIdCTime,
  k7zIdATime,
  k7zIdMTime,
  k7zIdWinAttrib,
  k7zIdComment,
  k7zIdEncodedHeader,
  k7zIdStartPos,
  k7zIdDummy
};

/* method ids (must match 7zDec.c) */
#define MID_COPY   0x00
#define MID_LZMA   0x030101
#define MID_LZMA2  0x21
#define MID_PPMD   0x030401
#define MID_BCJ    0x03030103
#define MID_ARM    0x03030501
#define MID_ARMT   0x03030701
#define MID_PPC    0x03030205
#define MID_SPARC  0x03030805
#define MID_IA64   0x03030401
#define MID_ARM64  0x0A
#define MID_RISCV  0x0B
#define MID_DELTA  0x03
#define MID_BCJ2   0x0303011B
#define MID_AES    0x06F10701

static void *SzAlloc(ISzAllocPtr p, size_t size) { (void)p; return zx_alloc(size); }
static void SzFree(ISzAllocPtr p, void *addr) { (void)p; zx_free(addr); }
static const ISzAlloc g_Alloc = { SzAlloc, SzFree };

/* ------------------------------------------------------------------ input */
typedef struct {
  ISeqInStream vt;
  ZxItem *items;
  const unsigned *streamItems;
  unsigned begin, end, k;
  ZxFile f;
  int open;
  int error;
  U32 crcFolder;
  U32 crcItem;
  U8 buf[ZX_IO_BUF];
} CInStream;

static SRes InRead(ISeqInStreamPtr pp, void *buf, size_t *size)
{
  CInStream *s = (CInStream *)(void *)pp;
  size_t want = *size;
  size_t done = 0;
  U8 *dst = (U8 *)buf;

  while (done < want) {
    if (s->k >= s->end) break;
    if (!s->open) {
      const ZxItem *it = &s->items[s->streamItems[s->k]];
      zx_progress(it->arc, s->k - s->begin + 1, s->end - s->begin);
      if (zx_cancelled()) { s->error = 1; *size = 0; return SZ_ERROR_READ; }
      s->crcItem = 0;
      if (!zx_open_read(&s->f, it->disk)) {
        zx_outs("\nERROR: cannot open for reading: ");
        zx_outs(it->disk);
        zx_outs("\n");
        s->error = 1;
        *size = 0;
        return SZ_ERROR_READ;
      }
      s->open = 1;
    }
    {
      U32 got = zx_read(&s->f, dst + done, (U32)(want - done));
      if (got == 0) {
        zx_close(&s->f);
        s->open = 0;
        s->k++;
        continue;
      }
      s->crcFolder = zx_crc32(s->crcFolder, dst + done, got);
      s->crcItem = zx_crc32(s->crcItem, dst + done, got);
      s->items[s->streamItems[s->k]].crc = s->crcItem;
      done += got;
    }
  }
  if (s->error) { *size = 0; return SZ_ERROR_READ; }
  *size = done;
  return SZ_OK;
}

/* ------------------------------------------------------------ filter chain */
/* Applies a branch/delta converter to the byte stream in front of the
 * compressor. The converter needs the previous bytes around (look-ahead), so
 * the tail that could not be converted yet is kept and re-fed. */
typedef struct {
  ISeqInStream vt;
  CInStream *src;
  int filter;
  unsigned deltaDist;
  U8 *buf;
  size_t filled;    /* valid bytes in buf */
  size_t ready;     /* converted bytes that may be handed out */
  size_t pos;       /* read position */
  U32 pc;
  U32 x86state;
  U8 deltaState[DELTA_STATE_SIZE];
  int eof;
  int error;
} CFilterIn;

static size_t FilterRooms(const CFilterIn *s) { return ZX_IO_BUF + 16 - s->filled; }

static SRes FilterFill(CFilterIn *s)
{
  /* drop what the consumer already took; keep the unconverted tail */
  if (s->pos) {
    size_t rest = s->filled - s->pos;
    if (rest) zx_memmove(s->buf, s->buf + s->pos, rest);
    s->filled = rest;
    s->pos = 0;
    s->ready = 0;
  }
  if (!s->eof) {
    size_t want = FilterRooms(s);
    size_t got = want;
    SRes res;
    if (want) {
      res = InRead(&s->src->vt, s->buf + s->filled, &got);
      if (res != SZ_OK) { s->error = 1; return res; }
      if (got == 0) s->eof = 1;
      s->filled += got;
    }
  }
  if (s->filled) {
    SizeT processed;
    U8 *first = s->buf;
    switch (s->filter) {
      case ZX_FILTER_DELTA:
        Delta_Encode(s->deltaState, s->deltaDist, s->buf, s->filled);
        processed = s->filled;
        break;
      case ZX_FILTER_BCJ:
        first = z7_BranchConvSt_X86_Enc(s->buf, s->filled, s->pc, &s->x86state);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_ARM:
        first = z7_BranchConv_ARM_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_ARMT:
        first = z7_BranchConv_ARMT_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_PPC:
        first = z7_BranchConv_PPC_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_SPARC:
        first = z7_BranchConv_SPARC_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_IA64:
        first = z7_BranchConv_IA64_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_ARM64:
        first = z7_BranchConv_ARM64_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      case ZX_FILTER_RISCV:
        first = z7_BranchConv_RISCV_Enc(s->buf, s->filled, s->pc);
        processed = (SizeT)(first - s->buf);
        break;
      default:
        processed = s->filled;
        break;
    }
    if (processed == 0 && !s->eof) return SZ_OK;   /* need more input */
    s->ready = processed;
    s->pc += (U32)processed;
    if (s->eof) s->ready = s->filled;              /* flush the tail as is */
  }
  return SZ_OK;
}

static SRes FilterRead(ISeqInStreamPtr pp, void *buf, size_t *size)
{
  CFilterIn *s = (CFilterIn *)(void *)pp;
  size_t want = *size, done = 0;

  while (done < want) {
    size_t avail = s->ready - s->pos;
    if (!avail) {
      SRes res;
      if (s->eof && s->pos >= s->filled) break;
      res = FilterFill(s);
      if (res != SZ_OK) { *size = 0; return res; }
      continue;
    }
    if (avail > want - done) avail = want - done;
    zx_memcpy((U8 *)buf + done, s->buf + s->pos, avail);
    s->pos += avail;
    done += avail;
  }
  *size = done;
  return SZ_OK;
}

/* --------------------------------------------------------------- output */
typedef struct {
  ISeqOutStream vt;
  ZxFile f;
  U64 pos;
  int error;
  U32 crc;
  Bool crc_on;
  /* -v volumes: the byte stream is split over "<name>.001", ".002", ... */
  U64 volLimit;
  U64 volBytes;
  unsigned volPart;
  char volBase[Z7X_PATH_MAX];
} COutStream;

static void VolName(const char *base, unsigned part, char *out, size_t cap)
{
  unsigned n = 0, i;
  for (i = 0; base[i] && i + 6 < cap; i++) n = i + 1;
  zx_memcpy(out, base, n);
  out[n]     = '.';
  out[n + 1] = (char)('0' + (part / 100) % 10);
  out[n + 2] = (char)('0' + (part / 10) % 10);
  out[n + 3] = (char)('0' + part % 10);
  out[n + 4] = 0;
}

/* open the next volume part; part 1 is created before any data is written */
static int VolOpenNext(COutStream *out)
{
  char name[Z7X_PATH_MAX + 8];
  out->volPart++;
  VolName(out->volBase, out->volPart, name, sizeof(name));
  if (!zx_open_new(&out->f, name)) return 0;
  out->volBytes = 0;
  return 1;
}

static size_t OutWrite(ISeqOutStreamPtr pp, const void *buf, size_t size);

/* tail writes must go through the stream in -v mode, or they land in part 1 */
static int TailWrite(COutStream *out, ZxFile *file, const void *p, size_t n, int vol)
{
  if (vol) {
    if (OutWrite(&out->vt, p, n) != n) return 0;
  } else if (!zx_write(file, p, (U32)n)) {
    return 0;
  }
  out->pos += n;
  return 1;
}

static size_t OutWrite(ISeqOutStreamPtr pp, const void *buf, size_t size)
{
  COutStream *out = (COutStream *)(void *)pp;
  if (out->volLimit) {
    /* split the request on volume boundaries */
    const U8 *p = (const U8 *)buf;
    size_t left = size;
    while (left) {
      U64 room = out->volLimit - out->volBytes;
      size_t n = (left > room) ? (size_t)room : left;
      if (n && !zx_write(&out->f, p, (U32)n)) { out->error = 1; return 0; }
      out->volBytes += n;
      p += n;
      left -= n;
      out->pos += n;
      if (out->volBytes >= out->volLimit && left) {
        zx_close(&out->f);
        if (!VolOpenNext(out)) { out->error = 1; return 0; }
      }
    }
    if (out->crc_on && size) out->crc = zx_crc32(out->crc, buf, size);
    return size;
  }
  if (size && !zx_write(&out->f, buf, (U32)size)) {
    out->error = 1;
    return 0;
  }
  if (out->crc_on && size) out->crc = zx_crc32(out->crc, buf, size);
  out->pos += size;
  return size;
}


/* -------------------------------------------------------------- encryption */
/* The compressor writes into this stream instead of the file: whole 16-byte
 * blocks are CBC encrypted, the tail is zero padded (exactly what 7-Zip does),
 * so the packed size in the header is the padded size while the AES coder's
 * unpack size is the unpadded one. */
typedef struct
{
  ISeqOutStream vt;
  COutStream *inner;
  void *aes;
  U8 buf[16];
  unsigned n;
  U64 raw;
  int error;
} CEncOut;

static size_t EncWrite(ISeqOutStreamPtr pp, const void *buf, size_t size)
{
  CEncOut *e = (CEncOut *)(void *)pp;
  const U8 *src = (const U8 *)buf;
  size_t left = size;

  if (e->error) return 0;
  e->raw += size;
  while (left) {
    size_t take = 16 - e->n;
    if (take > left) take = left;
    zx_memcpy(e->buf + e->n, src, take);
    e->n += (unsigned)take;
    src += take;
    left -= take;
    if (e->n == 16) {
      zx7z_aes_enc_block(e->aes, e->buf);
      if (OutWrite(&e->inner->vt, e->buf, 16) != 16) { e->error = 1; return 0; }
      e->n = 0;
    }
  }
  return size;
}

static int EncFlush(CEncOut *e)
{
  if (e->n) {
    zx_memset(e->buf + e->n, 0, 16 - e->n);
    zx7z_aes_enc_block(e->aes, e->buf);
    if (OutWrite(&e->inner->vt, e->buf, 16) != 16) return 0;
    e->n = 0;
  }
  return 1;
}

/* ----------------------------------------------------------------- header */

/* ------------------------------------------------------------------- PPMd */
/* The C SDK has no "encode this stream" wrapper for PPMd, only the range
 * coder and Ppmd7z_EncodeSymbols, so drive them here. 7-Zip stores the model
 * parameters as 5 property bytes: order, then the model size (LE 32). */
typedef struct
{
  IByteOut vt;
  U8 buf[4096];
  size_t n;
  int error;
  ISeqOutStreamPtr out;
} CPpmdOut;

static void PpmdOut_Write(IByteOutPtr pp, Byte b)
{
  CPpmdOut *o = (CPpmdOut *)(void *)pp;
  o->buf[o->n++] = b;
  if (o->n == sizeof(o->buf)) {
    if (o->out->Write(o->out, o->buf, o->n) != o->n) o->error = 1;
    o->n = 0;
  }
}

static SRes PpmdEncode(ISeqInStreamPtr src, ISeqOutStreamPtr dst, U32 order, U32 memSize,
                       Byte *props, unsigned *propsSize)
{
  CPpmd7 p;
  CPpmdOut out;
  U8 *buf;
  SRes res = SZ_OK;

  zx_memset(&p, 0, sizeof(p));
  zx_memset(&out, 0, sizeof(out));
  out.vt.Write = PpmdOut_Write;
  out.out = dst;

  Ppmd7_Construct(&p);
  if (!Ppmd7_Alloc(&p, memSize, &g_Alloc)) return SZ_ERROR_MEM;
  p.rc.enc.Stream = &out.vt;
  Ppmd7z_Init_RangeEnc(&p);
  Ppmd7_Init(&p, order);

  buf = (U8 *)zx_alloc(ZX_IO_BUF);
  if (!buf) { Ppmd7_Free(&p, &g_Alloc); return SZ_ERROR_MEM; }

  for (;;) {
    size_t got = ZX_IO_BUF;
    if (src->Read(src, buf, &got) != SZ_OK) { res = SZ_ERROR_READ; break; }
    if (got == 0) break;
    Ppmd7z_EncodeSymbols(&p, buf, buf + got);
    if (out.error) { res = SZ_ERROR_WRITE; break; }
    if (zx_cancelled()) { res = SZ_ERROR_READ; break; }
  }
  if (res == SZ_OK) {
    Ppmd7z_Flush_RangeEnc(&p);
    if (out.n && dst->Write(dst, out.buf, out.n) != out.n) res = SZ_ERROR_WRITE;
    if (out.error) res = SZ_ERROR_WRITE;
  }
  zx_free(buf);
  Ppmd7_Free(&p, &g_Alloc);

  props[0] = (Byte)order;
  props[1] = (Byte)(memSize & 0xFF);
  props[2] = (Byte)((memSize >> 8) & 0xFF);
  props[3] = (Byte)((memSize >> 16) & 0xFF);
  props[4] = (Byte)((memSize >> 24) & 0xFF);
  *propsSize = 5;
  return res;
}

static void put_container(ZxBuf *hdr, U32 id, ZxBuf *body)
{
  zx_buf_num(hdr, id);
  zx_buf_add(hdr, body->p, body->len);
  zx_buf_free(body);
}

static void put_block(ZxBuf *hdr, U32 id, ZxBuf *body)
{
  zx_buf_num(hdr, id);
  zx_buf_num(hdr, body->len);
  zx_buf_add(hdr, body->p, body->len);
  zx_buf_free(body);
}

typedef struct {
  U8 id[4];
  unsigned idLen;
  unsigned numStreams;    /* input streams, 1 except BCJ2 (4) */
  U8 props[8];
  unsigned propsSize;
} CCoder;

typedef struct {
  unsigned streamBegin, streamEnd;
  unsigned nPacks;                  /* 1 normally, 4 for a BCJ2 folder */
  unsigned packStream[4];           /* in-stream index fed by each pack */
  U64 packSize[4];
  U64 packedSize;
  U64 unpackSize;
  U32 crc;
  unsigned nCoders;
  U64 coderUnpack[ZX_MAX_CODERS];   /* per coder output size (AES differs) */
  CCoder coders[ZX_MAX_CODERS];
} CFolder;

static void put_coder(ZxBuf *b, const CCoder *c)
{
  U32 flag = c->idLen;
  if (c->propsSize) flag |= 0x20;
  if (c->numStreams > 1) flag |= 0x10;
  zx_buf_u8(b, flag);
  zx_buf_add(b, c->id, c->idLen);
  if (c->numStreams > 1) {
    zx_buf_num(b, c->numStreams);
    zx_buf_num(b, 1);            /* output streams */
  }
  if (c->propsSize) {
    zx_buf_num(b, c->propsSize);
    zx_buf_add(b, c->props, c->propsSize);
  }
}

static void set_coder_id(CCoder *c, U32 id, unsigned len)
{
  unsigned i;
  c->numStreams = 1;
  c->idLen = len;
  for (i = 0; i < len; i++) c->id[i] = (U8)(id >> (8 * (len - 1 - i)));
}

static int build_header(ZxBuf *hdr,
                        const ZxItem *items, unsigned nItems,
                        const unsigned *streamItems, unsigned nStreams,
                        const CFolder *folders, unsigned nFolders)
{
  ZxBuf main, pack, unpack, sub, files, body;
  unsigned i, f;
  unsigned numSubDigests = 0, numSubSizes = 0;

  (void)nStreams;
  for (f = 0; f < nFolders; f++) {
    unsigned numSub = folders[f].streamEnd - folders[f].streamBegin;
    if (numSub != 1) numSubDigests += numSub;
    if (numSub > 1) numSubSizes += numSub - 1;
  }

  zx_buf_init(&main);
  zx_buf_init(&pack);
  zx_buf_init(&unpack);
  zx_buf_init(&sub);
  zx_buf_init(&files);

  /* ---- kPackInfo: packed streams of all folders, in file order ---- */
  {
    unsigned total = 0;
    for (f = 0; f < nFolders; f++) total += folders[f].nPacks;
    zx_buf_num(&pack, 0);          /* PackPos */
    zx_buf_num(&pack, total);
    zx_buf_num(&pack, k7zIdSize);
    for (f = 0; f < nFolders; f++) {
      unsigned k;
      for (k = 0; k < folders[f].nPacks; k++) zx_buf_num(&pack, folders[f].packSize[k]);
    }
  }
  zx_buf_num(&pack, k7zIdEnd);

  /* ---- kUnpackInfo: coder chain per folder ---- */
  zx_buf_num(&unpack, k7zIdFolder);
  zx_buf_num(&unpack, nFolders);
  zx_buf_u8(&unpack, 0);           /* external = 0 */
  for (f = 0; f < nFolders; f++) {
    unsigned c;
    zx_buf_num(&unpack, folders[f].nCoders);
    for (c = 0; c < folders[f].nCoders; c++)
      put_coder(&unpack, &folders[f].coders[c]);
    if (folders[f].nCoders >= 2) {
      /* bonds: each coder's output feeds the next coder's first in-stream.
       * NumBonds is implicitly NumCoders-1, so no count is stored. InIndex is
       * the global in-stream number, OutIndex the producing coder. */
      unsigned c;
      for (c = 0; c + 1 < folders[f].nCoders; c++) {
        zx_buf_num(&unpack, c + 1);   /* InIndex  */
        zx_buf_num(&unpack, c);       /* OutIndex */
      }
    }
    if (folders[f].nPacks > 1) {
      unsigned k;
      for (k = 0; k < folders[f].nPacks; k++)
        zx_buf_num(&unpack, folders[f].packStream[k]);
    }
  }
  zx_buf_num(&unpack, k7zIdCodersUnpackSize);
  for (f = 0; f < nFolders; f++) {
    unsigned c;
    for (c = 0; c < folders[f].nCoders; c++)
      zx_buf_num(&unpack, folders[f].coderUnpack[c]);
  }
  zx_buf_num(&unpack, k7zIdCRC);
  zx_buf_u8(&unpack, 1);           /* all folder CRCs defined */
  for (f = 0; f < nFolders; f++) zx_buf_u32(&unpack, folders[f].crc);
  zx_buf_num(&unpack, k7zIdEnd);

  /* ---- kSubStreamsInfo ---- */
  zx_buf_num(&sub, k7zIdNumUnpackStream);
  for (f = 0; f < nFolders; f++)
    zx_buf_num(&sub, folders[f].streamEnd - folders[f].streamBegin);
  if (numSubSizes) {
    zx_buf_num(&sub, k7zIdSize);
    for (f = 0; f < nFolders; f++) {
      unsigned numSub = folders[f].streamEnd - folders[f].streamBegin;
      unsigned s;
      for (s = 0; s + 1 < numSub; s++)
        zx_buf_num(&sub, items[streamItems[folders[f].streamBegin + s]].size);
    }
  }
  if (numSubDigests) {
    zx_buf_num(&sub, k7zIdCRC);
    zx_buf_u8(&sub, 1);
    for (f = 0; f < nFolders; f++) {
      unsigned numSub = folders[f].streamEnd - folders[f].streamBegin;
      unsigned s;
      if (numSub == 1) continue;
      for (s = 0; s < numSub; s++)
        zx_buf_u32(&sub, items[streamItems[folders[f].streamBegin + s]].crc);
    }
  }
  zx_buf_num(&sub, k7zIdEnd);

  if (nFolders) {
    put_container(&main, k7zIdPackInfo, &pack);
    put_container(&main, k7zIdUnpackInfo, &unpack);
    put_container(&main, k7zIdSubStreamsInfo, &sub);
  } else {
    zx_buf_free(&pack);
    zx_buf_free(&unpack);
    zx_buf_free(&sub);
  }
  zx_buf_num(&main, k7zIdEnd);

  /* ---- kFilesInfo ---- */
  zx_buf_num(&files, nItems);
  {
    U8 *emptyFlags = (U8 *)zx_zalloc(nItems ? nItems : 1);
    unsigned nEmpty = 0;
    if (!emptyFlags) return 0;
    for (i = 0; i < nItems; i++)
      if (items[i].is_dir || items[i].size == 0) { emptyFlags[i] = 1; nEmpty++; }
    if (nEmpty) {
      zx_buf_init(&body);
      zx_buf_bits(&body, emptyFlags, nItems);
      put_block(&files, k7zIdEmptyStream, &body);

      {
        U8 *fileFlags = (U8 *)zx_zalloc(nEmpty);
        unsigned e = 0;
        if (fileFlags) {
          for (i = 0; i < nItems; i++)
            if (emptyFlags[i]) fileFlags[e++] = (U8)(items[i].is_dir ? 0 : 1);
          zx_buf_init(&body);
          zx_buf_bits(&body, fileFlags, nEmpty);
          put_block(&files, k7zIdEmptyFile, &body);
          zx_free(fileFlags);
        }
      }
    }
    zx_free(emptyFlags);
  }
  {
    zx_buf_init(&body);
    zx_buf_u8(&body, 0);           /* external = 0 */
    for (i = 0; i < nItems; i++) {
      char name[Z7X_PATH_MAX];
      U8 u16[Z7X_PATH_MAX * 2];
      unsigned len;
      zx_strcpy(name, sizeof(name), items[i].arc);
      zx_path_to_backslash(name);
      len = zx_ansi_to_utf16(name, u16, sizeof(u16));
      zx_buf_add(&body, u16, len);
    }
    put_block(&files, k7zIdName, &body);
  }
  {
    zx_buf_init(&body);
    zx_buf_u8(&body, 1);           /* all defined */
    zx_buf_u8(&body, 0);           /* external = 0 */
    for (i = 0; i < nItems; i++) {
      zx_buf_u32(&body, (U32)(items[i].mtime & 0xFFFFFFFFu));
      zx_buf_u32(&body, (U32)(items[i].mtime >> 32));
    }
    put_block(&files, k7zIdMTime, &body);
  }
  {
    zx_buf_init(&body);
    zx_buf_u8(&body, 1);
    zx_buf_u8(&body, 0);
    for (i = 0; i < nItems; i++)
      zx_buf_u32(&body, items[i].is_dir ? (items[i].attrib | 0x10u)
                                        : (items[i].attrib & ~0x10u));
    put_block(&files, k7zIdWinAttrib, &body);
  }
  zx_buf_num(&files, k7zIdEnd);

  zx_buf_num(hdr, k7zIdHeader);
  if (nFolders) put_container(hdr, k7zIdMainStreamsInfo, &main);
  else zx_buf_free(&main);
  put_container(hdr, k7zIdFilesInfo, &files);
  zx_buf_num(hdr, k7zIdEnd);

  return !hdr->oom && !files.oom;
}

/* ---------------------------------------------------------------- encode */
static const char *filter_name_of_path(const char *path)
{
  const char *ext = zx_path_ext(path);
  static const char *exe_ext[] = {
    ".exe", ".dll", ".sys", ".ocx", ".cpl", ".drv", ".efi", ".scr", NULL
  };
  int i;
  for (i = 0; exe_ext[i]; i++)
    if (zx_streq_no_case(ext, exe_ext[i])) return ext;
  return NULL;
}

/* 7-Zip applies the x86 branch filter to folders that contain executables */
static int auto_filter_for(const ZxItem *items, const unsigned *streamItems,
                           unsigned begin, unsigned end)
{
  unsigned s;
  for (s = begin; s < end; s++)
    if (filter_name_of_path(items[streamItems[s]].disk)) return ZX_FILTER_BCJ;
  return ZX_FILTER_NONE;
}



/* ------------------------------------------------------------------ BCJ2 */
/* BCJ2 splits x86 code into four streams: the main bytes, the CALL targets,
 * the JUMP targets and a range-coder stream that says where the branches were.
 * The container keeps the three side streams raw and compresses only "main",
 * so the folder is [compressor, BCJ2] with four packed streams
 * (main, call, jump, rc) written in that order -- the same layout 7-Zip emits
 * for "7z a -m0=BCJ2 -m1=LZMA2". */
#define ZX_BCJ2_BUF (128 * 1024)

typedef struct
{
  ISeqInStream vt;
  ISeqInStreamPtr src;
  CBcj2Enc enc;
  ZxBuf *side[3];              /* call, jump, rc */
  U8 *inBuf;
  size_t inLen, inPos;
  U8 *mainBuf;
  size_t mainLen, mainPos;
  U8 *sideBuf[3];
  int eof, error, finished;
  U64 mainTotal;
} CBcj2In;

static int Bcj2Step(CBcj2In *c)
{
  CBcj2Enc *p = &c->enc;
  int i;

  if (c->finished) return 0;

  if (c->inPos == c->inLen && !c->eof) {
    size_t got = ZX_BCJ2_BUF;
    if (c->src->Read(c->src, c->inBuf, &got) != SZ_OK) { c->error = 1; c->finished = 1; return 0; }
    c->inLen = got;
    c->inPos = 0;
    if (got == 0) c->eof = 1;
  }

  p->src = c->inBuf + c->inPos;
  p->srcLim = c->inBuf + c->inLen;
  p->finishMode = c->eof ? BCJ2_ENC_FINISH_MODE_END_STREAM
                         : BCJ2_ENC_FINISH_MODE_CONTINUE;
  p->bufs[0] = c->mainBuf;
  p->lims[0] = c->mainBuf + ZX_BCJ2_BUF;
  for (i = 0; i < 3; i++) {
    p->bufs[i + 1] = c->sideBuf[i];
    p->lims[i + 1] = c->sideBuf[i] + ZX_BCJ2_BUF;
  }

  Bcj2Enc_Encode(p);

  c->inPos = (size_t)(p->src - c->inBuf);
  c->mainLen = (size_t)(p->bufs[0] - c->mainBuf);
  c->mainPos = 0;
  c->mainTotal += c->mainLen;
  for (i = 0; i < 3; i++) {
    size_t n = (size_t)(p->bufs[i + 1] - c->sideBuf[i]);
    if (n) {
      zx_buf_add(c->side[i], c->sideBuf[i], n);
      if (c->side[i]->oom) { c->error = 1; c->finished = 1; }
    }
  }
  if (p->state == BCJ2_ENC_STATE_FINISHED) c->finished = 1;
  else if (c->eof && c->inPos == c->inLen && c->mainLen == 0 && !c->finished) {
    /* END_STREAM must always terminate the encoder; guard against a stall */
    c->finished = 1;
  }
  return (int)c->mainLen;
}

static SRes Bcj2Read(ISeqInStreamPtr pp, void *buf, size_t *size)
{
  CBcj2In *c = (CBcj2In *)(void *)pp;
  size_t want = *size, done = 0;
  U8 *dst = (U8 *)buf;

  while (done < want) {
    size_t avail;
    if (c->error) { *size = 0; return SZ_ERROR_READ; }
    if (c->mainPos < c->mainLen) {
      avail = c->mainLen - c->mainPos;
      if (avail > want - done) avail = want - done;
      zx_memcpy(dst + done, c->mainBuf + c->mainPos, avail);
      c->mainPos += avail;
      done += avail;
      continue;
    }
    if (c->finished) break;
    Bcj2Step(c);
  }
  *size = done;
  return SZ_OK;
}

static int Bcj2Init(CBcj2In *c, ISeqInStreamPtr src, ZxBuf *call, ZxBuf *jump, ZxBuf *rc,
                    U64 fileSize)
{
  zx_memset(c, 0, sizeof(*c));
  c->vt.Read = Bcj2Read;
  c->src = src;
  c->side[0] = call;
  c->side[1] = jump;
  c->side[2] = rc;
  c->inBuf = (U8 *)zx_alloc(ZX_BCJ2_BUF);
  c->mainBuf = (U8 *)zx_alloc(ZX_BCJ2_BUF);
  c->sideBuf[0] = (U8 *)zx_alloc(ZX_BCJ2_BUF);
  c->sideBuf[1] = (U8 *)zx_alloc(ZX_BCJ2_BUF);
  c->sideBuf[2] = (U8 *)zx_alloc(ZX_BCJ2_BUF);
  if (!c->inBuf || !c->mainBuf || !c->sideBuf[0] || !c->sideBuf[1] || !c->sideBuf[2])
    return 0;
  Bcj2Enc_Init(&c->enc);
  Bcj2Enc_SET_FileSize(&c->enc, fileSize);
  c->enc.relatLimit = 0 - (UInt32)0;   /* no conversion distance limit */
  return 1;
}

static void Bcj2Free(CBcj2In *c)
{
  if (c->inBuf) zx_free(c->inBuf);
  if (c->mainBuf) zx_free(c->mainBuf);
  if (c->sideBuf[0]) zx_free(c->sideBuf[0]);
  if (c->sideBuf[1]) zx_free(c->sideBuf[1]);
  if (c->sideBuf[2]) zx_free(c->sideBuf[2]);
}

/* --------------------------------------------------------- encoded header */
/* -mhc compresses the header with LZMA, -mhe encrypts it (both together are
 * allowed). The header then becomes its own one-folder stream written after
 * the data, and the file's start header points at a kEncodedHeader block that
 * describes it: PackInfo {PackPos, 1, size}, UnpackInfo {coders, unpack
 * sizes, header CRC}. */
typedef struct
{
  ISeqOutStream vt;
  ZxBuf *buf;
  int error;
} CMemOut;

static size_t MemWrite(ISeqOutStreamPtr pp, const void *buf, size_t size)
{
  CMemOut *m = (CMemOut *)(void *)pp;
  zx_buf_add(m->buf, buf, size);
  if (m->buf->oom) m->error = 1;
  return size;
}

typedef struct
{
  ISeqInStream vt;
  const U8 *p;
  size_t n, pos;
} CMemIn;

static SRes MemRead(ISeqInStreamPtr pp, void *buf, size_t *size)
{
  CMemIn *m = (CMemIn *)(void *)pp;
  size_t left = m->n - m->pos;
  if (*size > left) *size = left;
  if (*size) zx_memcpy(buf, m->p + m->pos, *size);
  m->pos += *size;
  return SZ_OK;
}

/* LZMA-compress a memory block into `dst`; fills the coder when asked. */
static int LzmaCompressMem(const U8 *src, size_t srcLen, ZxBuf *dst,
                           const ZxOptions *opt, CCoder *coder)
{
  CLzmaEncHandle enc = LzmaEnc_Create(&g_Alloc);
  CLzmaEncProps pr;
  CMemOut mo;
  CMemIn mi;
  SizeT propSize = LZMA_PROPS_SIZE;
  SRes res;

  if (!enc) return 0;
  zx_memset(&mo, 0, sizeof(mo));
  mo.vt.Write = MemWrite;
  mo.buf = dst;
  zx_memset(&mi, 0, sizeof(mi));
  mi.vt.Read = MemRead;
  mi.p = src;
  mi.n = srcLen;

  LzmaEncProps_Init(&pr);
  pr.level = opt->level;
  pr.numThreads = 1;
  pr.dictSize = 1u << 20;            /* the header is small: 1 MB is plenty */
  pr.writeEndMark = 1;
  pr.reduceSize = srcLen;
  LzmaEncProps_Normalize(&pr);
  if (LzmaEnc_SetProps(enc, &pr) != SZ_OK ||
      LzmaEnc_WriteProperties(enc, coder->props, &propSize) != SZ_OK) {
    LzmaEnc_Destroy(enc, &g_Alloc, &g_Alloc);
    return 0;
  }
  coder->propsSize = (unsigned)propSize;
  res = LzmaEnc_Encode(enc, &mo.vt, &mi.vt, NULL, &g_Alloc, &g_Alloc);
  LzmaEnc_Destroy(enc, &g_Alloc, &g_Alloc);
  if (res != SZ_OK || mo.error) return 0;
  return 1;
}

/* Write the encoded header after the data and return the block that the start
 * header must point at (caller owns *si). */
static int BuildEncodedHeader(ZxBuf *hdr, ZxBuf *packOut, ZxBuf *si, U64 packPos,
                              const ZxOptions *opt)
{
  ZxBuf pack;
  CCoder coders[2];
  unsigned nCoders = 0;
  U64 rawSize, packedSize, encryptedSize;
  U32 hdrCrc = zx_crc32(0, hdr->p, hdr->len);
  int encrypt = opt->header_encrypt && zx7z_have_password();
  int compress = opt->header_compress || opt->header_encrypt;

  if (!compress) return 0;

  zx_buf_init(&pack);
  zx_memset(coders, 0, sizeof(coders));

  if (encrypt) {
    CCoder *ac = &coders[nCoders++];
    set_coder_id(ac, MID_AES, 4);
    if (!zx7z_aes_make_props(ac->props, &ac->propsSize)) { zx_buf_free(&pack); return 0; }
  }
  {
    /* the header is always compressed (7-Zip does the same for -mhc and
     * -mhe: an encrypted header is also a compressed one) */
    CCoder *lc = &coders[nCoders++];
    set_coder_id(lc, MID_LZMA, 3);
    if (!LzmaCompressMem(hdr->p, hdr->len, &pack, opt, lc)) { zx_buf_free(&pack); return 0; }
    rawSize = pack.len;
  }
  if (nCoders == 0) { zx_buf_free(&pack); return 0; }

  if (encrypt) {
    U8 *tmp;
    void *aes;
    size_t i, blocks;
    encryptedSize = (rawSize + 15) & ~(U64)15;
    tmp = (U8 *)zx_alloc((size_t)encryptedSize);
    if (!tmp) { zx_buf_free(&pack); return 0; }
    zx_memset(tmp, 0, (size_t)encryptedSize);
    zx_memcpy(tmp, pack.p, pack.len);
    aes = zx7z_aes_enc_open(coders[0].props, coders[0].propsSize);
    if (!aes) { zx_free(tmp); zx_buf_free(&pack); return 0; }
    blocks = (size_t)(encryptedSize / 16);
    for (i = 0; i < blocks; i++) zx7z_aes_enc_block(aes, tmp + i * 16);
    zx7z_aes_enc_close(aes);
    zx_buf_free(&pack);
    zx_buf_init(&pack);
    zx_buf_add(&pack, tmp, (size_t)encryptedSize);
    zx_free(tmp);
    packedSize = encryptedSize;
  } else {
    packedSize = rawSize;
  }

  zx_buf_num(si, k7zIdEncodedHeader);
  zx_buf_num(si, k7zIdPackInfo);
  zx_buf_num(si, packPos);
  zx_buf_num(si, 1);
  zx_buf_num(si, k7zIdSize);
  zx_buf_num(si, packedSize);
  zx_buf_num(si, k7zIdEnd);

  zx_buf_num(si, k7zIdUnpackInfo);
  zx_buf_num(si, k7zIdFolder);
  zx_buf_num(si, 1);
  zx_buf_u8(si, 0);
  zx_buf_num(si, nCoders);
  {
    unsigned c;
    for (c = 0; c < nCoders; c++) put_coder(si, &coders[c]);
    for (c = 0; c + 1 < nCoders; c++) {
      zx_buf_num(si, c + 1);
      zx_buf_num(si, c);
    }
  }
  zx_buf_num(si, k7zIdCodersUnpackSize);
  {
    unsigned c;
    for (c = 0; c < nCoders; c++) {
      /* every coder but the last one unpacks into the next coder's input:
       * only the AES coder has a different size (the compressed, unpadded
       * header), everything else ends up as the header itself */
      zx_buf_num(si, (c == 0 && encrypt) ? rawSize : (U64)hdr->len);
    }
  }
  zx_buf_num(si, k7zIdCRC);
  zx_buf_u8(si, 1);
  zx_buf_u32(si, hdrCrc);
  zx_buf_num(si, k7zIdEnd);      /* end UnpackInfo */
  zx_buf_num(si, k7zIdEnd);      /* end StreamsInfo */

  zx_buf_add(packOut, pack.p, pack.len);
  zx_buf_free(&pack);
  return !packOut->oom && !si->oom;
}

int zx_archive_create(const char *arc_path, ZxItem *items, unsigned nItems,
                      const ZxOptions *opt)
{
  static const char signature[6] = { '7', 'z', (char)0xBC, (char)0xAF, 0x27, 0x1C };
  ZxFile file;
  COutStream outStream;
  CInStream inStream;
  unsigned *streamItems = NULL;
  unsigned nStreams = 0, nFolders = 0, i, f;
  CFolder *folders = NULL;
  CFilterIn *filt = NULL;
  ZxBuf hdr;
  U64 hdrPos = 0;
  CEncOut encOut;
  U64 encRaw = 0;
  int encrypt = 0;
  int result = 2;
  U64 totalIn = 0;

  zx_buf_init(&hdr);

  if (nItems == 0) {
    zx_outs("\nERROR: nothing to archive\n");
    return 2;
  }

  zx_items_sort(items, nItems);

  streamItems = (unsigned *)zx_alloc(sizeof(unsigned) * nItems);
  if (!streamItems) return 2;
  for (i = 0; i < nItems; i++) {
    items[i].crc = 0;
    if (!items[i].is_dir && items[i].size != 0) {
      streamItems[nStreams++] = i;
      totalIn += items[i].size;
    }
  }

  encrypt = opt->password_set && zx7z_have_password();
  zx_memset(&encOut, 0, sizeof(encOut));
  encOut.vt.Write = EncWrite;

  nFolders = nStreams ? (opt->solid ? 1 : nStreams) : 0;
  if (nFolders) {
    folders = (CFolder *)zx_zalloc(sizeof(CFolder) * nFolders);
    if (!folders) { zx_free(streamItems); return 2; }
    for (f = 0; f < nFolders; f++) {
      int filterId;
      CCoder *codec;
      if (opt->solid) { folders[f].streamBegin = 0; folders[f].streamEnd = nStreams; }
      else { folders[f].streamBegin = f; folders[f].streamEnd = f + 1; }

      filterId = opt->filter_set ? opt->filter
                                 : auto_filter_for(items, streamItems,
                                                   folders[f].streamBegin,
                                                   folders[f].streamEnd);

      /* Coders are listed in *decode* order, exactly like 7-Zip: coders[0]
       * consumes the packed stream, the last coder produces the file. For a
       * filter chain that means compressor first, filter second. */
      folders[f].nCoders = 0;
      if (encrypt) {
        /* the AES coder sits in front: it consumes the packed stream */
        CCoder *ac = &folders[f].coders[folders[f].nCoders++];
        set_coder_id(ac, MID_AES, 4);
        if (!zx7z_aes_make_props(ac->props, &ac->propsSize)) {
          zx_outs("\nERROR: cannot set up 7zAES (missing password?)\n");
          zx_free(folders);
          zx_free(streamItems);
          return 2;
        }
      }
      codec = &folders[f].coders[folders[f].nCoders++];
      switch (opt->method) {
        case ZX_METHOD_COPY:  set_coder_id(codec, MID_COPY, 1);  break;
        case ZX_METHOD_LZMA:  set_coder_id(codec, MID_LZMA, 3);  break;
        case ZX_METHOD_PPMD:  set_coder_id(codec, MID_PPMD, 3);  break;
        default:              set_coder_id(codec, MID_LZMA2, 1); break;
      }
      if (filterId != ZX_FILTER_NONE) {
        CCoder *fc = &folders[f].coders[folders[f].nCoders++];
        switch (filterId) {
          case ZX_FILTER_DELTA:
            set_coder_id(fc, MID_DELTA, 1);
            fc->propsSize = 1;
            fc->props[0] = (U8)((opt->delta_dist ? opt->delta_dist : 4) - 1);
            break;
          case ZX_FILTER_BCJ:   set_coder_id(fc, MID_BCJ, 4);   break;
          case ZX_FILTER_ARM:   set_coder_id(fc, MID_ARM, 4);   break;
          case ZX_FILTER_ARMT:  set_coder_id(fc, MID_ARMT, 4);  break;
          case ZX_FILTER_PPC:   set_coder_id(fc, MID_PPC, 4);   break;
          case ZX_FILTER_SPARC: set_coder_id(fc, MID_SPARC, 4); break;
          case ZX_FILTER_IA64:  set_coder_id(fc, MID_IA64, 4);  break;
          case ZX_FILTER_ARM64: set_coder_id(fc, MID_ARM64, 1); break;
          case ZX_FILTER_RISCV: set_coder_id(fc, MID_RISCV, 1); break;
          case ZX_FILTER_BCJ2:
            set_coder_id(fc, MID_BCJ2, 4);
            fc->numStreams = 4;
            break;
          default: folders[f].nCoders = 1; break;
        }
      }
    }
  }

  for (f = 0; f < nFolders; f++) {
    folders[f].nPacks = 1;
    folders[f].packStream[0] = 0;
  }

  zx_memset(&outStream, 0, sizeof(outStream));
  outStream.vt.Write = OutWrite;

  if (opt->vol_size) {
    /* -v: the archive lives in "<name>.001" .. "<name>.NNN" */
    unsigned n = 0, i;
    for (i = 0; arc_path[i] && i + 1 < sizeof(outStream.volBase); i++) n = i + 1;
    zx_memcpy(outStream.volBase, arc_path, n);
    outStream.volBase[n] = 0;
    outStream.volLimit = opt->vol_size;
    {
      char nm[Z7X_PATH_MAX + 8];
      VolName(outStream.volBase, 1, nm, sizeof(nm));
      if (!zx_open_new(&file, nm)) {
        zx_outs("\nERROR: cannot create volume file: ");
        zx_outs(nm);
        zx_outs("\n");
        zx_free(folders);
        zx_free(streamItems);
        return 2;
      }
      if (!zx_open_append(&outStream.f, nm)) {
        zx_close(&file);
        zx_outs("\nERROR: cannot reopen volume file for writing\n");
        zx_free(folders);
        zx_free(streamItems);
        return 2;
      }
      outStream.volPart = 1;
      outStream.volBytes = 0;
    }
  } else if (!zx_open_new(&file, arc_path)) {
    zx_outs("\nERROR: cannot create archive file: ");
    zx_outs(arc_path);
    zx_outs("\n");
    zx_free(folders);
    zx_free(streamItems);
    return 2;
  } else {
    outStream.f = file;
  }

  {
    U8 zero[32];
    zx_memset(zero, 0, sizeof(zero));
    if (OutWrite(&outStream.vt, zero, sizeof(zero)) != sizeof(zero)) {
      zx_close(&outStream.f);
      zx_free(folders);
      zx_free(streamItems);
      return 2;
    }
  }
  outStream.pos = 32;

  zx_memset(&inStream, 0, sizeof(inStream));
  inStream.vt.Read = InRead;
  inStream.items = items;
  inStream.streamItems = streamItems;

  zx_outs("Creating archive: ");
  zx_outs(arc_path);
  zx_outs("\n");

  for (f = 0; f < nFolders; f++) {
    U64 packedBefore = outStream.pos;
    unsigned s;
    int res = SZ_OK;
    const unsigned cbase = encrypt ? 1 : 0;   /* coders[0] is AES when on */
    CCoder *codec = &folders[f].coders[cbase];
    const CCoder *fc = folders[f].nCoders > cbase + 1 ? &folders[f].coders[cbase + 1] : NULL;
    ISeqOutStreamPtr dst;

    inStream.begin = folders[f].streamBegin;
    inStream.end = folders[f].streamEnd;
    inStream.k = inStream.begin;
    inStream.crcFolder = 0;
    inStream.error = 0;
    inStream.open = 0;

    if (fc && !filt) {
      filt = (CFilterIn *)zx_zalloc(sizeof(CFilterIn));
      if (!filt) { zx_outs("\nERROR: out of memory\n"); goto done; }
      filt->buf = (U8 *)zx_alloc(ZX_IO_BUF + 16);
      if (!filt->buf) { zx_outs("\nERROR: out of memory\n"); goto done; }
    }
    if (fc) {
      zx_memset(&filt->vt, 0, sizeof(filt->vt));
      filt->vt.Read = FilterRead;
      filt->src = &inStream;
      filt->filter = opt->filter_set ? opt->filter
                                     : auto_filter_for(items, streamItems,
                                                       folders[f].streamBegin,
                                                       folders[f].streamEnd);
      filt->deltaDist = opt->delta_dist ? opt->delta_dist : 4;
      filt->filled = filt->ready = filt->pos = 0;
      filt->pc = 0;
      filt->x86state = Z7_BRANCH_CONV_ST_X86_STATE_INIT_VAL;
      filt->eof = filt->error = 0;
      Delta_Init(filt->deltaState);
    }

    if (encrypt) {
      encOut.aes = zx7z_aes_enc_open(folders[f].coders[0].props, folders[f].coders[0].propsSize);
      encOut.inner = &outStream;
      encOut.n = 0;
      encOut.raw = 0;
      encOut.error = 0;
      if (!encOut.aes) { zx_outs("\nERROR: cannot start 7zAES\n"); goto done; }
      dst = &encOut.vt;
    } else
      dst = &outStream.vt;

    if (folders[f].nCoders > 0 &&
        folders[f].coders[folders[f].nCoders - 1].idLen == 4 &&
        folders[f].coders[folders[f].nCoders - 1].id[0] == 0x03 &&
        folders[f].coders[folders[f].nCoders - 1].id[1] == 0x03 &&
        folders[f].coders[folders[f].nCoders - 1].id[2] == 0x01 &&
        folders[f].coders[folders[f].nCoders - 1].id[3] == 0x1B) {
      /* [compressor, BCJ2]: compress "main", store call/jump/rc raw */
      ZxBuf call, jump, rc;
      CBcj2In bin;
      U64 fileBytes = 0, mainBytes = 0;
      unsigned si;
      for (si = folders[f].streamBegin; si < folders[f].streamEnd; si++)
        fileBytes += items[streamItems[si]].size;
      zx_buf_init(&call);
      zx_buf_init(&jump);
      zx_buf_init(&rc);
      if (!Bcj2Init(&bin, &inStream.vt, &call, &jump, &rc, fileBytes)) {
        zx_buf_free(&call); zx_buf_free(&jump); zx_buf_free(&rc);
        zx_outs("\nERROR: out of memory\n");
        goto done;
      }
      {
        U64 mainBefore = outStream.pos;
        if (codec->id[0] == MID_COPY && codec->idLen == 1) {
          U8 *tmp = (U8 *)zx_alloc(ZX_IO_BUF);
          if (!tmp) { Bcj2Free(&bin); zx_buf_free(&call); zx_buf_free(&jump); zx_buf_free(&rc); zx_outs("\nERROR: out of memory\n"); goto done; }
          for (;;) {
            size_t got = ZX_IO_BUF;
            if (Bcj2Read(&bin.vt, tmp, &got) != SZ_OK) { res = SZ_ERROR_READ; break; }
            if (got == 0) break;
            if (OutWrite(dst, tmp, got) != got) { res = SZ_ERROR_WRITE; break; }
          }
          zx_free(tmp);
        } else {
          CLzma2EncHandle enc2 = Lzma2Enc_Create(&g_Alloc, &g_Alloc);
          CLzma2EncProps props;
          if (!enc2) { Bcj2Free(&bin); zx_buf_free(&call); zx_buf_free(&jump); zx_buf_free(&rc); zx_outs("\nERROR: out of memory\n"); goto done; }
          Lzma2EncProps_Init(&props);
          props.lzmaProps.level = opt->level;
          props.lzmaProps.numThreads = (int)(opt->mt_threads ? opt->mt_threads : 1);
          props.numTotalThreads = (int)(opt->mt_threads ? opt->mt_threads : 1);
          props.lzmaProps.reduceSize = fileBytes;
          props.lzmaProps.writeEndMark = 1;
          if (opt->dict_size) props.lzmaProps.dictSize = (U32)opt->dict_size;
          if (opt->fb) props.lzmaProps.fb = opt->fb;
          props.numTotalThreads = 1;
          Lzma2EncProps_Normalize(&props);
          if (Lzma2Enc_SetProps(enc2, &props) != SZ_OK) {
            Lzma2Enc_Destroy(enc2);
            Bcj2Free(&bin); zx_buf_free(&call); zx_buf_free(&jump); zx_buf_free(&rc);
            zx_outs("\nERROR: LZMA2 parameters rejected\n");
            goto done;
          }
          codec->propsSize = 1;
          codec->props[0] = Lzma2Enc_WriteProperties(enc2);
          Lzma2Enc_SetDataSize(enc2, fileBytes);
          res = Lzma2Enc_Encode2(enc2, dst, NULL, NULL, &bin.vt, NULL, 0, NULL);
          Lzma2Enc_Destroy(enc2);
        }
        folders[f].packSize[0] = outStream.pos - mainBefore;
        if (res == SZ_OK && !bin.error) {
          if (!TailWrite(&outStream, &file, call.p, call.len, opt->vol_size != 0) ||
              !TailWrite(&outStream, &file, jump.p, jump.len, opt->vol_size != 0) ||
              !TailWrite(&outStream, &file, rc.p, rc.len, opt->vol_size != 0))
            res = SZ_ERROR_WRITE;
          folders[f].packSize[1] = call.len;
          folders[f].packSize[2] = jump.len;
          folders[f].packSize[3] = rc.len;
        }
      }
      mainBytes = bin.mainTotal;
      Bcj2Free(&bin);
      zx_buf_free(&call);
      zx_buf_free(&jump);
      zx_buf_free(&rc);
      if (bin.error) res = SZ_ERROR_READ;
      if (res != SZ_OK) {
        zx_outs("\nERROR: BCJ2 encoding failed\n");
        goto done;
      }
      folders[f].nPacks = 4;
      folders[f].packStream[0] = 0;      /* main, compressed */
      folders[f].packStream[1] = 2;      /* call */
      folders[f].packStream[2] = 3;      /* jump */
      folders[f].packStream[3] = 4;      /* range coder */
      folders[f].packedSize = folders[f].packSize[0] + folders[f].packSize[1] +
                              folders[f].packSize[2] + folders[f].packSize[3];
      folders[f].crc = inStream.crcFolder;
      folders[f].unpackSize = fileBytes;
      folders[f].coderUnpack[0] = mainBytes;     /* uncompressed "main" size */
      folders[f].coderUnpack[1] = fileBytes;
      goto folder_done;
    }

    if (codec->id[codec->idLen - 1] == MID_COPY && codec->idLen == 1) {
      /* store: copy the (optionally filtered) bytes straight out */
      U8 *tmp = (U8 *)zx_alloc(ZX_IO_BUF);
      ISeqInStreamPtr src = fc ? &filt->vt : &inStream.vt;
      if (!tmp) { zx_outs("\nERROR: out of memory\n"); goto done; }
      for (;;) {
        size_t got = ZX_IO_BUF;
        if (src->Read(src, tmp, &got) != SZ_OK) { res = SZ_ERROR_READ; break; }
        if (got == 0) break;
        if (OutWrite(dst, tmp, got) != got) { res = SZ_ERROR_WRITE; break; }
      }
      zx_free(tmp);
    } else if (codec->id[0] == MID_LZMA2 && codec->idLen == 1) {
      CLzma2EncHandle enc = Lzma2Enc_Create(&g_Alloc, &g_Alloc);
      CLzma2EncProps props;
      if (!enc) { zx_outs("\nERROR: out of memory\n"); goto done; }
      Lzma2EncProps_Init(&props);
      props.lzmaProps.level = opt->level;
      props.lzmaProps.numThreads = (int)(opt->mt_threads ? opt->mt_threads : 1);
      props.numTotalThreads = (int)(opt->mt_threads ? opt->mt_threads : 1);
      props.lzmaProps.reduceSize = totalIn;
      props.lzmaProps.writeEndMark = 1;
      if (opt->dict_size) props.lzmaProps.dictSize = (U32)opt->dict_size;
      if (opt->fb) props.lzmaProps.fb = opt->fb;
      if (opt->mc) props.lzmaProps.mc = (U32)opt->mc;
      props.numTotalThreads = 1;
      Lzma2EncProps_Normalize(&props);
      if (Lzma2Enc_SetProps(enc, &props) != SZ_OK) {
        Lzma2Enc_Destroy(enc);
        zx_outs("\nERROR: LZMA2 parameters rejected\n");
        goto done;
      }
      codec->propsSize = 1;
      codec->props[0] = Lzma2Enc_WriteProperties(enc);
      Lzma2Enc_SetDataSize(enc, totalIn);
      res = Lzma2Enc_Encode2(enc, dst, NULL, NULL,
                             fc ? &filt->vt : &inStream.vt, NULL, 0, NULL);
      Lzma2Enc_Destroy(enc);
    } else if (codec->id[0] == 0x03 && codec->idLen == 3 && codec->id[1] == 0x04 && codec->id[2] == 0x01) {
      /* PPMd */
      U32 order = (U32)(opt->ppmd_order ? opt->ppmd_order : 6);
      U64 memWanted = opt->ppmd_mem ? opt->ppmd_mem
                                    : (opt->dict_size ? opt->dict_size : (1u << 20));
      U32 memSize;
      if (memWanted < (1u << 20)) memWanted = 1u << 20;   /* 7-Zip's floor */
      if (memWanted > (U64)(64u << 20)) memWanted = (U64)(64u << 20);
      memSize = (U32)memWanted;
      if (order < PPMD7_MIN_ORDER) order = PPMD7_MIN_ORDER;
      if (order > 64) order = 64;
      res = PpmdEncode(fc ? &filt->vt : &inStream.vt, dst, order, memSize,
                       codec->props, &codec->propsSize);
    } else if (codec->id[0] == 0x03 && codec->idLen == 3) {
      /* LZMA */
      CLzmaEncHandle enc = LzmaEnc_Create(&g_Alloc);
      CLzmaEncProps props;
      SizeT propSize = LZMA_PROPS_SIZE;
      if (!enc) { zx_outs("\nERROR: out of memory\n"); goto done; }
      LzmaEncProps_Init(&props);
      props.level = opt->level;
      props.numThreads = (int)(opt->mt_threads ? opt->mt_threads : 1);
      props.writeEndMark = 0;
      props.reduceSize = totalIn;
      if (opt->dict_size) props.dictSize = (U32)opt->dict_size;
      if (opt->fb) props.fb = opt->fb;
      if (opt->mc) props.mc = (U32)opt->mc;
      LzmaEncProps_Normalize(&props);
      if (LzmaEnc_SetProps(enc, &props) != SZ_OK ||
          LzmaEnc_WriteProperties(enc, codec->props, &propSize) != SZ_OK) {
        LzmaEnc_Destroy(enc, &g_Alloc, &g_Alloc);
        zx_outs("\nERROR: LZMA parameters rejected (try -mx=5 -md=1m)\n");
        goto done;
      }
      codec->propsSize = (unsigned)propSize;
      res = LzmaEnc_Encode(enc, dst, fc ? &filt->vt : &inStream.vt,
                           NULL, &g_Alloc, &g_Alloc);
      LzmaEnc_Destroy(enc, &g_Alloc, &g_Alloc);
    } else {
      zx_outs("\nERROR: this build cannot encode that method\n");
      goto done;
    }

    if (inStream.error || outStream.error) {
      zx_outs("\nERROR: read/write failure while compressing\n");
      goto done;
    }
    if (res != SZ_OK) {
      if (res == SZ_ERROR_MEM)
        zx_outs("\nERROR: out of memory - dictionary too large, use -md=1m\n");
      else if (res == SZ_ERROR_READ)
        zx_outs("\nERROR: read failure\n");
      else if (res == SZ_ERROR_WRITE)
        zx_outs("\nERROR: write failure\n");
      else {
        zx_outs("\nERROR: encoder failed, code ");
        zx_outi((U64)res);
        zx_outs("\n");
      }
      goto done;
    }

    if (encrypt) {
      encRaw = encOut.raw;
      if (!EncFlush(&encOut) || encOut.error) {
        zx_outs("\nERROR: encryption write failure\n");
        goto done;
      }
      zx7z_aes_enc_close(encOut.aes);
      encOut.aes = NULL;
    }

    folders[f].packedSize = outStream.pos - packedBefore;
    folders[f].crc = inStream.crcFolder;
    folders[f].unpackSize = 0;
    for (s = folders[f].streamBegin; s < folders[f].streamEnd; s++)
      folders[f].unpackSize += items[streamItems[s]].size;
    {
      unsigned c;
      for (c = 0; c < folders[f].nCoders; c++)
        folders[f].coderUnpack[c] = folders[f].unpackSize;
      if (encrypt) folders[f].coderUnpack[0] = encRaw;   /* AES: unpadded size */
    }
    if (folders[f].nPacks == 1) folders[f].packSize[0] = folders[f].packedSize;
folder_done:
    ;
  }

  if (!build_header(&hdr, items, nItems, streamItems, nStreams, folders, nFolders)) {
    zx_outs("\nERROR: out of memory building header\n");
    goto done;
  }

  if (opt->header_compress || opt->header_encrypt) {
    /* the header becomes its own coded stream after the data */
    ZxBuf pack, si;
    ZxBuf *tail = &si;
    U64 packPos = outStream.pos - 32;
    U64 siPos;
    zx_buf_init(&pack);
    zx_buf_init(&si);
    if (!BuildEncodedHeader(&hdr, &pack, &si, packPos, opt)) {
      zx_buf_free(&pack);
      zx_buf_free(&si);
      zx_outs("\nERROR: cannot build the encoded header\n");
      goto done;
    }
    if (!TailWrite(&outStream, &file, pack.p, pack.len, opt->vol_size != 0)) {
      zx_buf_free(&pack);
      zx_buf_free(&si);
      zx_outs("\nERROR: cannot write the compressed header\n");
      goto done;
    }
    siPos = outStream.pos;
    if (!TailWrite(&outStream, &file, si.p, si.len, opt->vol_size != 0)) {
      zx_buf_free(&pack);
      zx_buf_free(&si);
      zx_outs("\nERROR: cannot write the header block\n");
      goto done;
    }
    {
      ZxBuf sh;
      U32 hcrc = zx_crc32(0, si.p, si.len);
      zx_buf_init(&sh);
      zx_buf_add(&sh, signature, 6);
      zx_buf_u8(&sh, 0);
      zx_buf_u8(&sh, 4);
      zx_buf_u32(&sh, 0);
      zx_buf_u64(&sh, siPos - 32);
      zx_buf_u64(&sh, si.len);
      zx_buf_u32(&sh, hcrc);
      zx_buf_patch_u32(&sh, 8, zx_crc32(0, sh.p + 12, 20));
      if (sh.len != 32 || sh.oom || !zx_seek(&file, 0) || !zx_write(&file, sh.p, 32)) {
        zx_buf_free(&sh);
        zx_buf_free(&pack);
        zx_buf_free(&si);
        zx_outs("\nERROR: cannot finalize archive header\n");
        goto done;
      }
      zx_buf_free(&sh);
    }
    zx_buf_free(&pack);
    zx_buf_free(&si);
    (void)tail;
  } else {
  hdrPos = outStream.pos;
  if (!TailWrite(&outStream, &file, hdr.p, hdr.len, opt->vol_size != 0)) {
    zx_outs("\nERROR: cannot write archive header\n");
    goto done;
  }

  {
    ZxBuf sh;
    U32 hcrc = zx_crc32(0, hdr.p, hdr.len);
    zx_buf_init(&sh);
    zx_buf_add(&sh, signature, 6);
    zx_buf_u8(&sh, 0);
    zx_buf_u8(&sh, 4);
    zx_buf_u32(&sh, 0);
    zx_buf_u64(&sh, hdrPos - 32);
    zx_buf_u64(&sh, hdr.len);
    zx_buf_u32(&sh, hcrc);
    zx_buf_patch_u32(&sh, 8, zx_crc32(0, sh.p + 12, 20));
    if (sh.len != 32 || sh.oom) { zx_buf_free(&sh); goto done; }
    if (opt->vol_size) zx_close(&outStream.f);
    if (!zx_seek(&file, 0) || !zx_write(&file, sh.p, 32)) {
      zx_buf_free(&sh);
      zx_outs("\nERROR: cannot finalize archive header\n");
      goto done;
    }
    zx_buf_free(&sh);
  }
  }

  zx_outs("Everything is Ok\n");
  result = 0;

done:
  zx_buf_free(&hdr);
  if (opt->vol_size) zx_close(&outStream.f);
  zx_close(&file);
  if (result != 0) zx_unlink(arc_path);
  if (filt) { zx_free(filt->buf); zx_free(filt); }
  zx_free(folders);
  zx_free(streamItems);
  return result;
}
