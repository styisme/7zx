/* fmt_rar.c -- RAR 1.5 .. 4.x (RAR3) archives, read only
 *
 * The decoder is a C port of the LZ scheme used by RAR 3.x ("unpack29/30"):
 * a 64 KB .. 4 MB history window, four Huffman tables (length+literal,
 * distance, low distance, repeat length) rebuilt at block boundaries, and a
 * small program filter that rearranges already decoded data (x86 E8 calls,
 * Itanium, delta, RGB and audio predictors).  Only the five standard
 * filters are executed; an archive that carries a custom filter program is
 * reported instead of producing garbage.  PPMd blocks are not handled.
 *
 * Writing the extraction logic is unRAR's licensed use case ("unRAR
 * source code may be used to extract RAR archives in any software"), so
 * this file only decodes; it never creates RAR archives.
 */
#include "../xfmt.h"
#ifdef RAR_TRACE
#include <stdio.h>
static int g_lastbits;
#endif

#define RAR_NC30   299
#define RAR_DC30   60
#define RAR_LDC30  17
#define RAR_RC30   28
#define RAR_BC30   20
#define RAR_TABSZ  (RAR_NC30 + RAR_DC30 + RAR_LDC30 + RAR_RC30)
#define RAR_MAXWIN 0x400000u
#define RAR_MAX_INC 0x10000u

/* ------------------------------------------------------------------- tables */
typedef struct {
  U16 num[RAR_NC30];
  U32 len[16];
  U32 pos[16];
  U32 maxnum;
} RarDec;

typedef struct {
  ZxFile *f;
  U64    pos;
  U64    end;
  U8     buf[1 << 15];
  U32    len, idx;
  int    err;
} RarSrc;

static int rar_src_fill(RarSrc *s)
{
  U32 want;
  if (!s->f || s->pos >= s->end) { s->err = 1; return 0; }
  want = (U32)(s->end - s->pos);
  if (want > sizeof(s->buf)) want = sizeof(s->buf);
  if (zx_read(s->f, s->buf, want) != want) { s->err = 1; return 0; }
  s->pos += want;
  s->len = want;
  s->idx = 0;
  return 1;
}

typedef struct {
  RarSrc *s;
  U64 acc;        /* bits, most significant first */
  int n;
  U64 consumed;
  int pad;        /* zero bytes fed past the end of the member */
} RarBits;

static int rb_need(RarBits *b, int nbits)
{
  while (b->n < nbits) {
    U8 c = 0;
    if (b->s->idx < b->s->len) {
      c = b->s->buf[b->s->idx++];
    } else if (rar_src_fill(b->s)) {
      c = b->s->buf[b->s->idx++];
    } else {
      /* the last symbol of a member may end a few bits before the byte
       * boundary: feed zeros, but do not hide a truncated stream forever */
      if (++b->pad > 4) { b->s->err = 1; return 0; }
      c = 0;
    }
    b->acc = (b->acc << 8) | c;
    b->n += 8;
  }
  return 1;
}

static U32 rb_peek16(RarBits *b)
{
  if (!rb_need(b, 16)) return 0;
  return (U32)((b->acc >> (b->n - 16)) & 0xFFFF);
}

static void rb_drop(RarBits *b, int nbits)
{
  if (nbits <= 0) return;
  b->n -= nbits;
  b->consumed += (U64)nbits;
  b->acc &= ((((U64)1) << b->n) - 1);
}

static void rb_align_byte(RarBits *b)
{
  rb_drop(b, (int)((8 - (b->consumed & 7)) & 7));
}

static void rar_make_table(const U8 *lens, RarDec *d, unsigned size)
{
  U32 count[16];
  U32 copy[16];
  U32 upper = 0;
  unsigned i;

  zx_memset(count, 0, sizeof(count));
  for (i = 0; i < size; i++) count[lens[i] & 0x0F]++;
  count[0] = 0;
  zx_memset(d->num, 0, size * sizeof(d->num[0]));
  d->pos[0] = 0;
  d->len[0] = 0;
  for (i = 1; i < 16; i++) {
    upper += count[i];
    d->len[i] = upper << (16 - i);
    upper <<= 1;
    d->pos[i] = d->pos[i - 1] + count[i - 1];
  }
  for (i = 0; i < 16; i++) copy[i] = d->pos[i];
  for (i = 0; i < size; i++) {
    unsigned bl = lens[i] & 0x0F;
    if (bl) d->num[copy[bl]++] = (U16)i;
  }
  d->maxnum = size;
}

static U32 rar_decode(RarBits *b, const RarDec *d)
{
  U32 field = rb_peek16(b) & 0xFFFE;
  unsigned bits;
  U32 dist, pos;

  for (bits = 1; bits < 15; bits++)
    if (field < d->len[bits]) break;
  /* bits == 15 means "no code matched"; unrar still decodes such a field
   * against the length-14 limit and lets the bounds check map it to
   * entry 0, so keep the same behaviour instead of a plain zero. */
  rb_drop(b, (int)bits);
  dist = field - d->len[bits - 1];
  dist >>= (16 - bits);
  pos = d->pos[bits] + dist;
  if (pos >= d->maxnum) pos = 0;
  return d->num[pos];
}

/* --------------------------------------------------------------- filters */
enum { RF_NONE = 0, RF_E8, RF_E8E9, RF_ITANIUM, RF_RGB, RF_AUDIO, RF_DELTA };

static U32 rar_rd32(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

static void rar_wr32(U8 *p, U32 v)
{
  p[0] = (U8)v; p[1] = (U8)(v >> 8); p[2] = (U8)(v >> 16); p[3] = (U8)(v >> 24);
}

static U32 itan_get_bits(const U8 *d, U32 bitPos, U32 bitCount)
{
  U32 addr = bitPos / 8, bit = bitPos & 7, v;
  v = (U32)d[addr] | ((U32)d[addr + 1] << 8) |
      ((U32)d[addr + 2] << 16) | ((U32)d[addr + 3] << 24);
  v >>= bit;
  return v & (0xFFFFFFFFu >> (32 - bitCount));
}

static void itan_set_bits(U8 *d, U32 v, U32 bitPos, U32 bitCount)
{
  U32 addr = bitPos / 8, bit = bitPos & 7;
  U32 andMask = ~((0xFFFFFFFFu >> (32 - bitCount)) << bit);
  U32 i;
  v <<= bit;
  for (i = 0; i < 4; i++) {
    d[addr + i] = (U8)((d[addr + i] & andMask) | v);
    andMask = (andMask >> 8) | 0xFF000000u;
    v >>= 8;
  }
}

/* in: src (len bytes), out: dst (len bytes, may equal src) */
static int rar_apply_filter(int type, const U32 *r, const U8 *src, U8 *dst,
                            U32 size, U64 fileOffset)
{
  switch (type) {
    case RF_E8:
    case RF_E8E9: {
      U32 pos = 0;
      U8 second = (type == RF_E8E9) ? 0xE9 : 0xE8;
      zx_memcpy(dst, src, size);
      while (pos + 5 <= size) {
        U8 c = dst[pos];
        if (c == 0xE8 || c == second) {
          U32 off = pos + 1 + (U32)fileOffset;
          U32 addr = rar_rd32(dst + pos + 1);
          if (addr & 0x80000000u) {
            if (!((addr + off) & 0x80000000u)) rar_wr32(dst + pos + 1, addr + 0x1000000u);
          } else if ((addr - 0x1000000u) & 0x80000000u) {
            rar_wr32(dst + pos + 1, addr - off);
          }
          pos += 5;
        } else {
          pos++;
        }
      }
      return 1;
    }
    case RF_ITANIUM: {
      static const U8 masks[16] = { 4,4,6,6,0,0,7,7,4,4,0,0,4,4,0,0 };
      U32 pos = 0, off = (U32)(fileOffset >> 4);
      zx_memcpy(dst, src, size);
      while (pos + 21 <= size) {
        int byte = (int)(dst[pos] & 0x1F) - 0x10;
        if (byte >= 0) {
          U8 mask = masks[byte];
          if (mask) {
            unsigned i;
            for (i = 0; i <= 2; i++) {
              if (mask & (1u << i)) {
                U32 startPos = i * 41 + 5;
                U32 op = itan_get_bits(dst + pos, startPos + 37, 4);
                if (op == 5) {
                  U32 val = itan_get_bits(dst + pos, startPos + 13, 20);
                  itan_set_bits(dst + pos, (val - off) & 0xFFFFF, startPos + 13, 20);
                }
              }
            }
          }
        }
        pos += 16;
        off++;
      }
      return 1;
    }
    case RF_DELTA: {
      U32 channels = r[0];
      U32 ch, sp = 0;   /* source bytes are consumed across all channels */
      if (!channels || channels > 1024 || size > (1u << 20)) return 0;
      for (ch = 0; ch < channels; ch++) {
        U8 prev = 0;
        U32 dp;
        for (dp = ch; dp < size; dp += channels) {
          prev = (U8)(prev - src[sp++]);
          dst[dp] = prev;
        }
      }
      return 1;
    }
    case RF_RGB: {
      U32 width = r[0] - 3, posR = r[1], ch, i, sp = 0;
      if (size < 3 || width > size || posR > 2) return 0;
      for (ch = 0; ch < 3; ch++) {
        U32 prev = 0;
        for (i = ch; i < size; i += 3) {
          U32 predicted;
          if (i >= width + 3) {
            U32 up = dst[i - width];
            U32 ul = dst[i - width - 3];
            int pa, pb, pc;
            predicted = (prev + up - ul) & 0xFF;
            pa = (int)predicted - (int)prev; if (pa < 0) pa = -pa;
            pb = (int)predicted - (int)up;   if (pb < 0) pb = -pb;
            pc = (int)predicted - (int)ul;   if (pc < 0) pc = -pc;
            if (pa <= pb && pa <= pc) predicted = prev;
            else if (pb <= pc) predicted = up;
            else predicted = ul;
          } else {
            predicted = prev;
          }
          prev = (U8)(predicted - src[sp++]);
          dst[i] = (U8)prev;
        }
      }
      for (i = posR; i + 2 < size; i += 3) {
        U8 g = dst[i + 1];
        dst[i] = (U8)(dst[i] + g);
        dst[i + 2] = (U8)(dst[i + 2] + g);
      }
      return 1;
    }
    case RF_AUDIO: {
      U32 channels = r[0], ch;
      U32 sp = 0;
      if (!channels || channels > 128 || size > (1u << 20)) return 0;
      for (ch = 0; ch < channels; ch++) {
        U32 prevByte = 0, prevDelta = 0, dif[7];
        int d1 = 0, d2 = 0, d3, k1 = 0, k2 = 0, k3 = 0;
        U32 i, byteCount = 0;
        zx_memset(dif, 0, sizeof(dif));
        for (i = ch; i < size; i += channels, byteCount++) {
          U32 predicted, curByte;
          int d;
          d3 = d2;
          d2 = (int)prevDelta - d1;
          d1 = (int)prevDelta;
          predicted = 8 * prevByte + (U32)(k1 * d1 + k2 * d2 + k3 * d3);
          predicted = (predicted >> 3) & 0xFF;
          curByte = src[sp++];
          predicted = (predicted - curByte) & 0xFF;
          dst[i] = (U8)predicted;
          prevDelta = (U32)(signed char)((int)predicted - (int)prevByte);
          prevByte = predicted;
          d = (int)(signed char)curByte;
          d = (U32)d << 3;
          {
            int a0 = d, a1 = d - d1, a2 = d + d1, a3 = d - d2,
                a4 = d + d2, a5 = d - d3, a6 = d + d3;
            if (a0 < 0) a0 = -a0;
            if (a1 < 0) a1 = -a1;
            if (a2 < 0) a2 = -a2;
            if (a3 < 0) a3 = -a3;
            if (a4 < 0) a4 = -a4;
            if (a5 < 0) a5 = -a5;
            if (a6 < 0) a6 = -a6;
            dif[0] += (U32)a0; dif[1] += (U32)a1; dif[2] += (U32)a2;
            dif[3] += (U32)a3; dif[4] += (U32)a4; dif[5] += (U32)a5;
            dif[6] += (U32)a6;
          }
          if ((byteCount & 0x1F) == 0) {
            U32 minDif = dif[0], which = 0;
            unsigned j;
            dif[0] = 0;
            for (j = 1; j < 7; j++) {
              if (dif[j] < minDif) { minDif = dif[j]; which = j; }
              dif[j] = 0;
            }
            switch (which) {
              case 1: if (k1 >= -16) k1--; break;
              case 2: if (k1 < 16) k1++; break;
              case 3: if (k2 >= -16) k2--; break;
              case 4: if (k2 < 16) k2++; break;
              case 5: if (k3 >= -16) k3--; break;
              case 6: if (k3 < 16) k3++; break;
            }
          }
        }
      }
      return 1;
    }
    default:
      return 0;
  }
}

/* ------------------------------------------------------------ unpack state */
typedef struct {
  U32 start;
  U32 len;
  int type;
  U32 initr[7];
  int nextWindow;
  int parent;
} RarFilter;

typedef struct {
  XArc   *a;
  XSink  *sink;
  U8     *win;
  U32     winSize, mask;
  U32     unp, wr;
  U64     written;
  U64     limit;       /* member size, 0 = unknown */
  RarDec  ld, dd, ldd, rd;
  U8      oldTable[RAR_TABSZ];
  U32     oldDist[4];
  U32     prevLowDist;
  int     lowDistRep;
  U32     lastLength;
  int     tablesRead;
  RarFilter prg[128];
  int     nprg;
  RarFilter flt[128];
  int     nflt;
  int     lastFilter;
  U32     oldFilterLen[128];
  U8     *tmp;         /* filter scratch, 2 * block */
  U32     tmpCap;
  U64     fileOffset;  /* current output offset, used by the filters */
  int     skipWrite;
} RarUnp;

static void rar_unp_free(RarUnp *u)
{
  if (u->win) { zx_free(u->win); u->win = NULL; }
  if (u->tmp) { zx_free(u->tmp); u->tmp = NULL; }
}

static int rar_flush_area(RarUnp *u, U32 from, U32 to)
{
  U32 size = (to - from) & u->mask;
  if (!size) return 1;
  if (u->limit && u->written + size > u->limit) {
    U64 keep = u->limit - u->written;
    size = (U32)keep;
    if (!size) return 1;
  }
  if (!u->skipWrite && u->sink && u->sink->write) {
    if (from + size <= u->winSize) {
      if (!u->sink->write(u->sink->h, u->win + from, size)) return 0;
    } else {
      U32 first = u->winSize - from;
      if (!u->sink->write(u->sink->h, u->win + from, first)) return 0;
      if (!u->sink->write(u->sink->h, u->win, size - first)) return 0;
    }
  }
  u->written += size;
  u->fileOffset += size;
  return 1;
}

static int rar_tmp_reserve(RarUnp *u, U32 need)
{
  if (need <= u->tmpCap) return 1;
  if (u->tmp) zx_free(u->tmp);
  u->tmpCap = need + (need >> 1) + 64;
  u->tmp = (U8 *)zx_alloc(u->tmpCap);
  if (!u->tmp) { u->tmpCap = 0; return 0; }
  return 1;
}

/* copy a window range (may wrap) into dst */
static void rar_gather(const RarUnp *u, U32 start, U32 len, U8 *dst)
{
  if (start + len <= u->winSize) {
    zx_memcpy(dst, u->win + start, len);
  } else {
    U32 first = u->winSize - start;
    zx_memcpy(dst, u->win + start, first);
    zx_memcpy(dst + first, u->win, len - first);
  }
}

static int rar_write_buf(RarUnp *u)
{
  U32 writtenBorder = u->wr;
  U32 writeSize = (u->unp - writtenBorder) & u->mask;
  int i;

  for (i = 0; i < u->nprg; i++) {
    RarFilter *f = &u->prg[i];
    U32 blockStart, blockLen, blockEnd;
    if (!f->type) continue;
    if (f->nextWindow) { f->nextWindow = 0; continue; }
    blockStart = f->start;
    blockLen = f->len;
    if (((blockStart - writtenBorder) & u->mask) >= writeSize) continue;
    if (writtenBorder != blockStart) {
      if (!rar_flush_area(u, writtenBorder, blockStart)) return 0;
      writtenBorder = blockStart;
      writeSize = (u->unp - writtenBorder) & u->mask;
    }
    if (blockLen > writeSize) {
      /* the filter block is not complete yet, wait for more data */
      u->wr = writtenBorder;
      return 1;
    }
    blockEnd = (blockStart + blockLen) & u->mask;
    if (!rar_tmp_reserve(u, blockLen * 2 + 64)) return 0;
#ifdef RAR_TRACE
    fprintf(stderr, "[FLT] type=%d start=%u len=%u ofs=%llu\n", f->type,
            (unsigned)blockStart, (unsigned)blockLen,
            (unsigned long long)u->fileOffset);
#endif
    rar_gather(u, blockStart, blockLen, u->tmp);
    /* the predictors read the source area and write a separate destination
     * area, exactly like the VM memory layout (Mem[0..n) -> Mem[n..2n)) */
    if (!rar_apply_filter(f->type, f->initr, u->tmp, u->tmp + blockLen,
                          blockLen, u->fileOffset)) return 0;
    {
      U32 outLen = blockLen;
      if (u->limit && u->written + outLen > u->limit)
        outLen = (U32)(u->limit - u->written);
      if (!u->skipWrite && u->sink && u->sink->write && outLen &&
          !u->sink->write(u->sink->h, u->tmp + blockLen, outLen)) return 0;
    }
    u->written += blockLen;
    u->fileOffset += blockLen;
    f->type = 0;
    writtenBorder = blockEnd;
    writeSize = (u->unp - writtenBorder) & u->mask;
  }
  if (!rar_flush_area(u, writtenBorder, u->unp)) return 0;
  u->wr = u->unp;
  return 1;
}

static int rar_copy_match(RarUnp *u, U32 length, U32 distance)
{
  U32 src = u->unp - distance;
  if (distance > u->winSize) distance = u->winSize;
  if (distance > u->unp) src += u->winSize;
  while (length--) {
    u->win[u->unp] = u->win[src & u->mask];
    u->unp = (u->unp + 1) & u->mask;
    src++;
  }
  return 1;
}

static U32 rar_vm_read_data(RarBits *b)
{
  U32 data = rb_peek16(b);
  switch (data & 0xC000) {
    case 0:
      rb_drop(b, 6);
      return (data >> 10) & 0x0F;
    case 0x4000:
      if ((data & 0x3C00) == 0) {
        data = 0xFFFFFF00u | ((data >> 2) & 0xFF);
        rb_drop(b, 14);
      } else {
        data = (data >> 6) & 0xFF;
        rb_drop(b, 10);
      }
      return data;
    case 0x8000:
      rb_drop(b, 2);
      data = rb_peek16(b);
      rb_drop(b, 16);
      return data;
    default:
      rb_drop(b, 2);
      data = rb_peek16(b) << 16;
      rb_drop(b, 16);
      data |= rb_peek16(b);
      rb_drop(b, 16);
      return data;
  }
}

static int rar_std_filter(U32 crc, U32 size)
{
  static const struct { U32 len, crc; int type; } list[] = {
    { 53,  0xAD576887u, RF_E8 },
    { 57,  0x3CD7E57Eu, RF_E8E9 },
    { 120, 0x3769893Fu, RF_ITANIUM },
    { 29,  0x0E06077Du, RF_DELTA },
    { 149, 0x1C2C5DC8u, RF_RGB },
    { 216, 0xBC85E701u, RF_AUDIO }
  };
  unsigned i;
  for (i = 0; i < sizeof(list) / sizeof(list[0]); i++)
    if (list[i].len == size && list[i].crc == crc) return list[i].type;
  return RF_NONE;
}

static int rar_add_vm_code(RarUnp *u, U32 firstByte, const U8 *code, U32 codeSize)
{
  RarBits vb;
  RarSrc msrc;
  U32 filtPos, blockStart, blockLen, i;
  int type, slot;
  U32 initr[7];

  if (codeSize == 0 || codeSize > 0x10000) return 0;
  zx_memset(&msrc, 0, sizeof(msrc));
  zx_memcpy(msrc.buf, code, codeSize);
  msrc.len = codeSize;
  msrc.idx = 0;
  msrc.pos = 0;
  msrc.end = 0;
  zx_memset(&vb, 0, sizeof(vb));
  vb.s = &msrc;
  zx_memset(&initr, 0, sizeof(initr));

  if (firstByte & 0x80) {
    filtPos = rar_vm_read_data(&vb);
    if (!filtPos) {
      u->nflt = 0;
      u->lastFilter = 0;
      zx_memset(u->oldFilterLen, 0, sizeof(u->oldFilterLen));
    } else {
      filtPos--;
    }
  } else {
    filtPos = (U32)u->lastFilter;
  }
  if (filtPos > (U32)u->nflt || filtPos > 128) return 0;
  u->lastFilter = (int)filtPos;

  blockStart = rar_vm_read_data(&vb);
  if (firstByte & 0x40) blockStart += 258;

  if (firstByte & 0x20) {
    blockLen = rar_vm_read_data(&vb);
    if (filtPos < 128) u->oldFilterLen[filtPos] = blockLen;
  } else {
    blockLen = (filtPos < 128) ? u->oldFilterLen[filtPos] : 0;
  }

  if (firstByte & 0x10) {
    U32 initMask = rb_peek16(&vb) >> 9;
    rb_drop(&vb, 7);
    for (i = 0; i < 7; i++)
      if (initMask & (1u << i)) initr[i] = rar_vm_read_data(&vb);
  }
  initr[4] = blockLen;

  type = RF_NONE;
  if (filtPos == (U32)u->nflt) {
    U32 vmSize = rar_vm_read_data(&vb);
    U8 vmCode[0x10000];
    U32 crc;
    if (!vmSize || vmSize >= 0x10000) return 0;
    for (i = 0; i < vmSize; i++) {
      vmCode[i] = (U8)(rb_peek16(&vb) >> 8);
      rb_drop(&vb, 8);
    }
    {   /* RAR stores a single byte XOR checksum in code[0] */
      U8 xs = 0;
      for (i = 1; i < vmSize; i++) xs ^= vmCode[i];
      if (xs != vmCode[0]) return 0;
    }
    crc = zx_crc32(0, vmCode, vmSize);
#ifdef RAR_TRACE
    fprintf(stderr, "[vm] size=%u crc=%08x code=", (unsigned)vmSize, (unsigned)crc);
    for (i = 0; i < vmSize; i++) fprintf(stderr, "%02x", vmCode[i]);
    fprintf(stderr, "\n");
#endif
    type = rar_std_filter(crc, vmSize);
    if (type == RF_NONE) {
      xf_set_error(u->a, "this RAR member uses a custom filter program, which is not supported");
      return 0;
    }
    if (u->nflt < 128) u->flt[u->nflt].type = type;
    u->nflt++;
  } else {
    type = u->flt[filtPos].type;
  }

  if (u->nprg >= 127) return 0;
  slot = u->nprg++;
  u->prg[slot].start = (blockStart + u->unp) & u->mask;
  u->prg[slot].len = blockLen;
  u->prg[slot].type = type;
  u->prg[slot].parent = (int)filtPos;
  zx_memcpy(u->prg[slot].initr, initr, sizeof(initr));
  u->prg[slot].nextWindow = (u->wr != u->unp) &&
      (((u->wr - u->unp) & u->mask) <= blockStart);
  return 1;
}

static int rar_read_vm_code(RarUnp *u, RarBits *b)
{
  U32 first = rb_peek16(b) >> 8;
  U32 len = (first & 7) + 1;
  U8 code[0x10000];
  U32 i;
  rb_drop(b, 8);
  if (len == 7) {
    len = (rb_peek16(b) >> 8) + 7;
    rb_drop(b, 8);
  } else if (len == 8) {
    len = rb_peek16(b);
    rb_drop(b, 16);
  }
  if (!len || len > sizeof(code)) return 0;
  for (i = 0; i < len; i++) {
    code[i] = (U8)(rb_peek16(b) >> 8);
    rb_drop(b, 8);
    if (b->s->err) return 0;
  }
  return rar_add_vm_code(u, first, code, len);
}

static int rar_read_tables(RarUnp *u, RarBits *b)
{
  U8 bitLength[RAR_BC30];
  U8 table[RAR_TABSZ];
  U32 i;

  rb_align_byte(b);   /* every table starts on a byte boundary */
  if (rb_peek16(b) & 0x8000) {
    xf_set_error(u->a, "this RAR member is PPMd compressed, which is not supported");
    return 0;
  }
  u->prevLowDist = 0;
  u->lowDistRep = 0;
  if (!(rb_peek16(b) & 0x4000)) zx_memset(u->oldTable, 0, sizeof(u->oldTable));
  rb_drop(b, 2);

  for (i = 0; i < RAR_BC30; i++) {
    U32 len = rb_peek16(b) >> 12;
    rb_drop(b, 4);
    if (len == 15) {
      U32 zeros = rb_peek16(b) >> 12;
      rb_drop(b, 4);
      if (!zeros) {
        bitLength[i] = 15;
      } else {
        zeros += 2;
        while (zeros-- && i < RAR_BC30) bitLength[i++] = 0;
        i--;
      }
    } else {
      bitLength[i] = (U8)len;
    }
    if (b->s->err) return 0;
  }
#ifdef RAR_TRACE
  fprintf(stderr, "[dbg] BD:");
  for (i = 0; i < RAR_BC30; i++) fprintf(stderr, " %u", (unsigned)bitLength[i]);
  fprintf(stderr, "\n");
#endif
  rar_make_table(bitLength, &u->rd, RAR_BC30);

  for (i = 0; i < RAR_TABSZ;) {
    U32 number = rar_decode(b, &u->rd);
    if (b->s->err) return 0;
    if (number < 16) {
      table[i] = (U8)((number + u->oldTable[i]) & 0x0F);
      i++;
    } else if (number < 18) {
      U32 n;
      if (number == 16) {
        n = (rb_peek16(b) >> 13) + 3;
        rb_drop(b, 3);
      } else {
        n = (rb_peek16(b) >> 9) + 11;
        rb_drop(b, 7);
      }
      if (i == 0) return 0;
      while (n-- && i < RAR_TABSZ) table[i] = table[i - 1], i++;
    } else {
      U32 n;
      if (number == 18) {
        n = (rb_peek16(b) >> 13) + 3;
        rb_drop(b, 3);
      } else {
        n = (rb_peek16(b) >> 9) + 11;
        rb_drop(b, 7);
      }
      while (n-- && i < RAR_TABSZ) table[i++] = 0;
    }
  }
  u->tablesRead = 1;
#ifdef RAR_TRACE
  fprintf(stderr, "[TAB] unp=%u ", (unsigned)u->unp);
  for (i = 0; i < RAR_TABSZ; i++) fprintf(stderr, "%x", (unsigned)table[i]);
  fprintf(stderr, "\n");
#endif
  rar_make_table(table, &u->ld, RAR_NC30);
  rar_make_table(table + RAR_NC30, &u->dd, RAR_DC30);
  rar_make_table(table + RAR_NC30 + RAR_DC30, &u->ldd, RAR_LDC30);
  rar_make_table(table + RAR_NC30 + RAR_DC30 + RAR_LDC30, &u->rd, RAR_RC30);
  zx_memcpy(u->oldTable, table, sizeof(u->oldTable));
  return 1;
}

static int rar_read_end_of_block(RarUnp *u, RarBits *b)
{
  U32 field = rb_peek16(b);
  int newTable, newFile = 0;
  if (field & 0x8000) {
    newTable = 1;
    rb_drop(b, 1);
  } else {
    newFile = 1;
    newTable = (field & 0x4000) != 0;
    rb_drop(b, 2);
  }
  u->tablesRead = !newTable;
  if (newFile) return 0;
  return rar_read_tables(u, b);
}

/* Decode one member.  Returns 0 ok, 2 data error, 3 sink refused, 1 truncated. */
static int rar_unpack(RarUnp *u, RarBits *b, U64 unpsize, int solidContinuation)
{
  static const U16 lDecode[28] = { 0,1,2,3,4,5,6,7,8,10,12,14,16,20,24,28,
                                   32,40,48,56,64,80,96,112,128,160,192,224 };
  static const U8 lBits[28] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
                                3,3,3,3,4,4,4,4,5,5,5,5 };
  static const U8 sDDecode[8] = { 0,4,8,16,32,64,128,192 };
  static const U8 sDBits[8] = { 2,2,3,4,5,6,6,6 };
  static int dDecode[RAR_DC30];
  static U8 dBits[RAR_DC30];
  int rc = 0;

  if (!dDecode[1]) {
    static const U8 counts[19] = { 4,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,14,0,12 };
    int dist = 0, bitLength = 0, slot = 0, i, j;
    for (i = 0; i < 19; i++, bitLength++)
      for (j = 0; j < counts[i]; j++, slot++, dist += (1 << bitLength)) {
        dDecode[slot] = dist;
        dBits[slot] = (U8)bitLength;
      }
  }

  if (!solidContinuation) {
    u->tablesRead = 0;
    u->unp = u->wr = 0;
    zx_memset(u->oldTable, 0, sizeof(u->oldTable));
    u->oldDist[0] = u->oldDist[1] = u->oldDist[2] = u->oldDist[3] = 0;
    u->prevLowDist = 0;
    u->lowDistRep = 0;
    u->lastLength = 0;
    u->nflt = 0;
    u->nprg = 0;
    u->lastFilter = 0;
    zx_memset(u->oldFilterLen, 0, sizeof(u->oldFilterLen));
    zx_memset(u->win, 0, u->winSize);
  } else if (!u->tablesRead) {
    /* a solid member continues the previous one; tables are kept */
  }

  if (!u->tablesRead && !rar_read_tables(u, b)) return b->s->err ? 1 : 2;

  u->limit = (unpsize == 0xFFFFFFFFull) ? 0 : unpsize;
  for (;;) {
    U32 number;

    if (u->limit && u->written + (U64)((u->unp - u->wr) & u->mask) >= u->limit)
      break;
    u->unp &= u->mask;
    if (u->wr != u->unp && ((u->wr - u->unp) & u->mask) <= RAR_MAX_INC) {
      if (!rar_write_buf(u)) return 3;
      if (u->written > unpsize) return 0;
    }
    if (b->s->err) { rc = 1; break; }

#ifdef RAR_TRACE
    {
      U64 bp0 = b->consumed;
      number = rar_decode(b, &u->ld);
      g_lastbits = (int)(b->consumed - bp0);
    }
#else
    number = rar_decode(b, &u->ld);
#endif
    if (b->s->err) { rc = 1; break; }
#ifdef RAR_TRACE
    fprintf(stderr, "T %u %u %d\n", (unsigned)number, (unsigned)u->unp, g_lastbits);
#endif

    if (number < 256) {
      u->win[u->unp] = (U8)number;
      u->unp = (u->unp + 1) & u->mask;
      continue;
    }
    if (number >= 271) {
      U32 length = lDecode[number - 271] + 3;
      U32 bits = lBits[number - 271];
      U32 distNumber, distance;
      if (bits) {
        length += rb_peek16(b) >> (16 - bits);
        rb_drop(b, (int)bits);
      }
      distNumber = rar_decode(b, &u->dd);
      distance = dDecode[distNumber] + 1;
      bits = dBits[distNumber];
      if (bits) {
        if (distNumber > 9) {
          if (bits > 4) {
            distance += (rb_peek16(b) >> (20 - bits)) << 4;
            rb_drop(b, (int)bits - 4);
          }
          if (u->lowDistRep > 0) {
            u->lowDistRep--;
            distance += u->prevLowDist;
          } else {
            U32 lowDist = rar_decode(b, &u->ldd);
            if (lowDist == 16) {
              u->lowDistRep = 16 - 1;
              distance += u->prevLowDist;
            } else {
              distance += lowDist;
              u->prevLowDist = lowDist;
            }
          }
        } else {
          distance += rb_peek16(b) >> (16 - bits);
          rb_drop(b, (int)bits);
        }
      }
      if (distance >= 0x2000) {
        length++;
        if (distance >= 0x40000) length++;
      }
#ifdef RAR_TRACE
      fprintf(stderr, "M %u %u %u\n", (unsigned)distance, (unsigned)length, (unsigned)u->unp);
#endif
      u->oldDist[3] = u->oldDist[2];
      u->oldDist[2] = u->oldDist[1];
      u->oldDist[1] = u->oldDist[0];
      u->oldDist[0] = distance;
      u->lastLength = length;
      if (!rar_copy_match(u, length, distance)) { rc = 2; break; }
      continue;
    }
    if (number == 256) {
      if (!rar_read_end_of_block(u, b)) break;
      continue;
    }
    if (number == 257) {
      if (!rar_read_vm_code(u, b)) { rc = 2; break; }
      continue;
    }
    if (number == 258) {
      if (u->lastLength) {
        if (!rar_copy_match(u, u->lastLength, u->oldDist[0])) { rc = 2; break; }
      }
      continue;
    }
    if (number < 263) {
      U32 distNum = number - 259;
      U32 distance = u->oldDist[distNum];
      U32 lengthNumber, length;
      U32 i;
      for (i = distNum; i > 0; i--) u->oldDist[i] = u->oldDist[i - 1];
      u->oldDist[0] = distance;
      lengthNumber = rar_decode(b, &u->rd);
      length = lDecode[lengthNumber] + 2;
      if (lBits[lengthNumber]) {
        length += rb_peek16(b) >> (16 - lBits[lengthNumber]);
        rb_drop(b, lBits[lengthNumber]);
      }
      u->lastLength = length;
      if (!rar_copy_match(u, length, distance)) { rc = 2; break; }
      continue;
    }
    if (number < 272) {
      U32 distance = sDDecode[number - 263] + 1;
      U32 bits = sDBits[number - 263];
      if (bits) {
        distance += rb_peek16(b) >> (16 - bits);
        rb_drop(b, (int)bits);
      }
      u->oldDist[3] = u->oldDist[2];
      u->oldDist[2] = u->oldDist[1];
      u->oldDist[1] = u->oldDist[0];
      u->oldDist[0] = distance;
      u->lastLength = 2;
      if (!rar_copy_match(u, 2, distance)) { rc = 2; break; }
      continue;
    }
  }

  if (rc == 0 || rc == 2) {
    if (!rar_write_buf(u)) rc = 3;
  }
  return rc;
}

/* ------------------------------------------------------------- container */
typedef struct {
  U64 dataOff;
  U64 packSize;
  U64 unpSize;
  U32 method;
  U32 unpVer;
  U32 flags;
  U32 winSize;
  U32 crc;
  U32 attr;
  U32 hostOs;
  U32 isDir;
} RarFileEnt;

typedef struct {
  RarFileEnt *fi;
  unsigned    n;
  unsigned   *fileOfEnt;
  unsigned    nent;
  int         solid;
  int         rar5;
  U64         pos;
} RarAux;

static U32 r16(const U8 *p) { return (U32)p[0] | ((U32)p[1] << 8); }
static U32 r32(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

static U64 dos_time_to_ft(U32 dos)
{
  return xf_dos_time((U16)(dos >> 16), (U16)(dos & 0xFFFF));
}

int xf_rar_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U8 m[8];
  RarAux *z;
  RarFileEnt *fi = NULL;
  unsigned nfi = 0, cap = 0, nent = 0;
  U64 pos;
  int solid = 0;

  if (!zx_seek(f, 0) || zx_read(f, m, 8) != 8 ||
      !(m[0] == 'R' && m[1] == 'a' && m[2] == 'r' && m[3] == '!' &&
        m[4] == 0x1A && m[5] == 0x07)) {
    xf_set_error(a, "not a RAR archive");
    return 1;
  }
  if (m[6] == 0x01 && m[7] == 0x00) {
    xf_set_error(a, "RAR 5 archives are not supported yet");
    return 1;
  }
  if (m[6] != 0x00) {
    xf_set_error(a, "unknown RAR variant");
    return 1;
  }

  pos = 7;
  while (pos + 7 <= size) {
    U8 h[32];
    U32 type, flags, headSize, addSize = 0;
    U64 next;

    if (!zx_seek(f, pos) || zx_read(f, h, 7) != 7) break;
    type = h[2];
    flags = r16(h + 3);
    headSize = r16(h + 5);
    if (headSize < 7 || pos + headSize > size) break;
    if (flags & 0x8000) {
      if (zx_read(f, h + 7, 4) != 4) break;
      addSize = r32(h + 7);
    }
    next = pos + headSize + addSize;

    if (type == 0x73) {
      if (flags & 0x0001) solid = 1;
      if (flags & 0x0080) {
        xf_set_error(a, "encrypted RAR archives are not supported");
        break;
      }
    } else if (type == 0x74) {
      RarFileEnt e;
      U8 fh[32];
      U32 nameSize;
      char name[Z7X_PATH_MAX];
      U32 got;
      U32 headFlags = flags;

      if (headSize < 32 || !zx_seek(f, pos) || zx_read(f, fh, 32) != 32) break;
      zx_memset(&e, 0, sizeof(e));
      e.packSize = r32(fh + 7);
      e.unpSize = r32(fh + 11);
      e.crc = r32(fh + 16);
      e.attr = r32(fh + 28);
      e.hostOs = fh[15];
      e.flags = headFlags;
      e.unpVer = fh[24];
      e.method = fh[25];
      nameSize = r16(fh + 26);
      if (nameSize == 0 || nameSize >= sizeof(name)) break;
      e.winSize = 0x10000u << ((headFlags & 0x00E0) >> 5);
      if (headFlags & 0x0100) {
        U8 hi[8];
        if (zx_read(f, hi, 8) != 8) break;
        e.packSize |= (U64)r32(hi) << 32;
        e.unpSize |= (U64)r32(hi + 4) << 32;
        if (!zx_seek(f, pos + 40)) break;
      }
      got = zx_read(f, name, nameSize);
      if (got != nameSize) break;
      name[nameSize] = 0;
      {
        unsigned i;
        for (i = 0; i < nameSize; i++) if (name[i] == '/') name[i] = '\\';
      }
      e.dataOff = pos + headSize;
      if (headFlags & 0x0004) {
        /* encrypted member */
        xf_set_error(a, "encrypted RAR members are not supported");
        break;
      }
      if (nfi == cap) {
        unsigned ncap = cap ? cap * 2 : 32;
        RarFileEnt *nf = (RarFileEnt *)zx_zalloc(sizeof(RarFileEnt) * ncap);
        if (!nf) { xf_set_error(a, "out of memory"); break; }
        if (fi) {
          zx_memcpy(nf, fi, sizeof(RarFileEnt) * nfi);
          zx_free(fi);
        }
        fi = nf;
        cap = ncap;
      }
      {
        int isDir = (headFlags & 0x0002) != 0;
        if (!isDir) {
          if (e.hostOs == 3)          /* Unix: st_mode in the attribute word */
            isDir = ((e.attr & 0xF000u) == 0x4000u);
          else
            isDir = (e.attr & 0x10u) != 0;
        }
        e.isDir = (U32)isDir;
        fi[nfi] = e;
        xf_add_entry(a, name, e.unpSize, e.packSize,
                     dos_time_to_ft(r32(fh + 20)), e.crc,
                     e.attr ? e.attr : (isDir ? 0x10 : 0x20), isDir, 1);
      }
      nent++;
      nfi++;
    } else if (type == 0x7A) {
      break;
    }
    pos = next;
    if (!headSize) break;
  }

  if (!nfi) {
    if (fi) zx_free(fi);
    if (!xf_error(a)[0]) xf_set_error(a, "no readable files in this RAR archive");
    return 0;
  }

  z = (RarAux *)zx_zalloc(sizeof(RarAux));
  if (!z) {
    zx_free(fi);
    xf_set_error(a, "out of memory");
    return 1;
  }
  z->fi = fi;
  z->n = nfi;
  z->nent = nent;
  z->solid = solid;
  z->rar5 = 0;
  xf_set_aux(a, z);
  return 0;
}

int xf_rar_extract_all(XArc *a, XSink *sink, char **masks, unsigned n_masks)
{
  RarAux *z = (RarAux *)xf_aux(a);
  RarUnp u;
  RarBits b;
  RarSrc src;
  unsigned i;
  int rc = 0;
  int prevDecoded = 0;

  if (!z) return 2;
  zx_memset(&u, 0, sizeof(u));
  zx_memset(&b, 0, sizeof(b));
  zx_memset(&src, 0, sizeof(src));
  u.a = a;
  u.sink = sink;
  if (sink) sink->owner = (void *)a;

  for (i = 0; i < z->n && !rc; i++) {
    const XEntry *e = xf_entry(a, i);
    RarFileEnt *fe = &z->fi[i];
    int want;
    int openOk = 0;
    U32 winSize;

    if (!e) break;
    want = !e->is_dir && xf_mask_hit(e->name, masks, n_masks);

    if (fe->method != 0x30 && fe->method != 0x31 && fe->method != 0x32 &&
        fe->method != 0x33 && fe->method != 0x34 && fe->method != 0x35) {
      if (want) { xf_set_error(a, "unsupported RAR compression method"); rc = 2; }
      prevDecoded = 0;
      continue;
    }

    winSize = fe->winSize;
    if (winSize < 0x10000) winSize = 0x10000;
    if (winSize > RAR_MAXWIN) winSize = RAR_MAXWIN;
    if (e->is_dir || fe->isDir) {
      if (sink && sink->open) {
        sink->open(sink->h, i, e->name, 0, e->mtime);
        if (sink->close) sink->close(sink->h, 1);
      }
      continue;
    }
    if (!want) {
      /* still decode solid members to keep the window in sync */
      if (!z->solid) { prevDecoded = 0; continue; }
      u.skipWrite = 1;
    } else {
      u.skipWrite = 0;
      if (sink && sink->open)
        openOk = sink->open(sink->h, i, e->name, fe->unpSize, e->mtime);
      if (sink && sink->open && !openOk) { prevDecoded = 0; continue; }
    }

    if (!u.win || u.winSize != winSize) {
      if (u.win) zx_free(u.win);
      u.win = (U8 *)zx_zalloc(winSize);
      u.winSize = winSize;
      u.mask = winSize - 1;
      u.unp = u.wr = 0;
      u.written = 0;
      u.fileOffset = 0;
      prevDecoded = 0;
      if (!u.win) { rc = 2; break; }
    }

    zx_memset(&src, 0, sizeof(src));
    zx_memset(&b, 0, sizeof(b));
    src.f = xf_file(a);
    src.pos = fe->dataOff;
    src.end = fe->dataOff + fe->packSize;
    if (src.end > xf_arc_size(a)) src.end = xf_arc_size(a);
    src.len = 0;
    src.idx = 0;
    b.s = &src;
    if (!zx_seek(src.f, src.pos)) { rc = 1; break; }

    if (fe->method == 0x30) {
      U64 left = fe->packSize;
      if (!zx_seek(src.f, src.pos)) { rc = 1; break; }
      while (left) {
        U8 buf[1 << 14];
        U32 got = (U32)(left > sizeof(buf) ? sizeof(buf) : left);
        if (zx_read(src.f, buf, got) != got) { rc = 1; break; }
        if (!u.skipWrite && sink && sink->write && !sink->write(sink->h, buf, got)) {
          rc = 3;
          break;
        }
        u.written += got;
        u.fileOffset += got;
        left -= got;
      }
      prevDecoded = 0;
    } else {
      U64 oldWritten = u.written;
      u.written = 0;
      u.fileOffset = 0;
      rc = rar_unpack(&u, &b, fe->unpSize, z->solid && prevDecoded);
      u.written = oldWritten + u.written;
      prevDecoded = (rc == 0 || rc == 2);
    }

    if (openOk && sink && sink->close) sink->close(sink->h, rc == 0);
    u.skipWrite = 0;
    if (rc) break;
  }

  rar_unp_free(&u);
  return rc;
}
