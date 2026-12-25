/* fmt_cab.c -- read-only Microsoft Cabinet reader
 *
 * Methods: none (0), MSZIP (1: raw deflate per block, 32 KB history) and
 * LZX (3).  Quantum (2) only ever appeared in a few 1997 Microsoft
 * installers; it is refused with a message.
 *
 * LZX is implemented from the published format description: the bit stream
 * is made of 16 bit little endian words read most significant bit first,
 * blocks are verbatim / aligned offset / uncompressed, the Huffman code
 * lengths are delta coded against a 20 symbol pretree, and the three
 * repeated match offsets are updated the way the specification says.  When
 * the stream header announces 32 bit x86 data, the E8 translation is undone
 * on every 32 KB frame.
 *
 * A cabinet is a set of folders, and a folder is one continuous compressed
 * stream that several files are carved out of.  Extraction therefore decodes
 * each folder once and splits its output between the entries it holds.
 */
#include "../xfmt.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  U64 off;              /* file offset of the first CFDATA record */
  U32 nblocks;
  U32 method;
  U32 winbits;
} CabFolder;

typedef struct {
  U64 size;
  U64 uoff;             /* start offset inside the folder output */
  U32 folder;
  U32 attrib;
  U64 mtime;
} CabFile;

typedef struct CabAux_s {
  CabFolder *fo;
  unsigned   nfo;
  CabFile   *fi;
  unsigned   nfi;
  unsigned  *file_of_ent;   /* entry index -> file index */
  unsigned   nent;
  U32        reserve_cfdata;
} CabAux;

static U32 c16(const U8 *p) { return (U32)p[0] | ((U32)p[1] << 8); }
static U32 c32(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

typedef struct {
  XSink    *sink;
  struct CabAux_s *z;
  unsigned *ent;            /* entry indices, sorted by offset */
  unsigned  n, cur;
  U64       pos;
  U64       end;
  int       open;
  int       err;
} CabOut;

static int cab_out_write(CabOut *o, CabAux *z, const U8 *p, U32 n);

/* ------------------------------------------------------------ folder input */
typedef struct {
  ZxFile *f;
  U64  next;            /* offset of the next CFDATA record */
  U32  left;
  U32  reserve;
  U8  *buf;
  U32  len, pos;
  int  err;
} CabSrc;

static int src_block(CabSrc *s)
{
  U8 hdr[8];
  U32 cbData;

  if (!s->left) return 0;
  if (!zx_seek(s->f, s->next) || zx_read(s->f, hdr, 8) != 8) { s->err = 1; return 0; }
  cbData = c16(hdr + 4);
  s->next += 8 + s->reserve;
  s->left--;
  if (cbData > (1u << 16)) { s->err = 1; return 0; }
  if (!s->buf) {
    s->buf = (U8 *)zx_alloc(1u << 16);
    if (!s->buf) { s->err = 1; return 0; }
  }
  if (zx_read(s->f, s->buf, cbData) != cbData) { s->err = 1; return 0; }
  s->next += cbData;
  s->len = cbData;
  s->pos = 0;
  return 1;
}

static int src_bytes(CabSrc *s, U8 *out, U32 n)
{
  while (n) {
    U32 take;
    if (s->pos >= s->len) {
      if (!src_block(s)) return 0;
    }
    take = s->len - s->pos;
    if (take > n) take = n;
    zx_memcpy(out, s->buf + s->pos, take);
    s->pos += take;
    out += take;
    n -= take;
  }
  return 1;
}

/* --------------------------------------------------------------------- LZX */
#define LZX_SLOTS 51
#define LZX_MAIN_MAX (256 + LZX_SLOTS * 8)

static const U8 lzx_extra[LZX_SLOTS] = {
  0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,
  14,14,15,15,16,16,17,17,17,17,17,17,17,17,17,17,17,17,17,17,17
};

static const U32 lzx_posbase[LZX_SLOTS] = {
  0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384,
  512, 768, 1024, 1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576,
  32768, 49152, 65536, 98304, 131072, 196608, 262144, 393216, 524288,
  655360, 786432, 917504, 1048576, 1179648, 1310720, 1441792, 1572864,
  1703936, 1835008, 1966080, 2097152
};

typedef struct {
  U16 count[17];
  U16 first[17];
  U16 index[17];
  U16 symbol[LZX_MAIN_MAX];
} LzxHuff;

typedef struct {
  CabSrc *src;
  U64 acc;
  int nbits;
  int err;
} LzxBits;

static int lzx_fill(LzxBits *b, int need)
{
  while (b->nbits < need) {
    U8 w[2];
    if (!src_bytes(b->src, w, 2)) { b->err = 1; return 0; }
    b->acc = (b->acc << 16) | ((U64)w[0] | ((U64)w[1] << 8));
    b->nbits += 16;
  }
  return 1;
}

static U32 lzx_get(LzxBits *b, int n)
{
  U32 v;
  if (n <= 0) return 0;
  if (!lzx_fill(b, n)) return 0;
  v = (U32)((b->acc >> (b->nbits - n)) & ((((U64)1) << n) - 1));
  b->nbits -= n;
  b->acc &= ((((U64)1) << b->nbits) - 1);
  return v;
}

/* drop the tail of the current 16 bit word */
static void lzx_align(LzxBits *b)
{
  int d = b->nbits & 15;
  b->nbits -= d;
  b->acc &= ((((U64)1) << b->nbits) - 1);
}

static int lzx_build(LzxHuff *h, const U8 *lens, unsigned n)
{
  unsigned i, len;
  int left;
  U16 offs[18];

  zx_memset(h->count, 0, sizeof(h->count));
  for (i = 0; i < n; i++)
    if (lens[i] && lens[i] <= 16) h->count[lens[i]]++;
  left = 1;
  for (len = 1; len <= 16; len++) {
    left <<= 1;
    left -= h->count[len];
    if (left < 0) return -1;
  }
  {
    U16 code = 0, idx = 0;
    for (len = 1; len <= 16; len++) {
      h->first[len] = code;
      h->index[len] = idx;
      code = (U16)(code + h->count[len]);
      idx = (U16)(idx + h->count[len]);
      code <<= 1;
    }
  }
  offs[1] = 0;
  for (len = 2; len <= 16; len++) offs[len] = (U16)(offs[len - 1] + h->count[len - 1]);
  for (i = 0; i < n; i++)
    if (lens[i] && lens[i] <= 16) h->symbol[offs[lens[i]]++] = (U16)i;
  return left;
}

static int lzx_decode(LzxBits *b, const LzxHuff *h)
{
  U32 code = 0;
  int len;
  for (len = 1; len <= 16; len++) {
    int idx;
    code = (code << 1) | lzx_get(b, 1);
    if (b->err) return -1;
    idx = (int)code - (int)h->first[len];
    if (idx >= 0 && idx < (int)h->count[len])
      return h->symbol[h->index[len] + idx];
  }
  return -1;
}

static int lzx_read_lens(LzxBits *b, U8 *lens, unsigned first, unsigned last,
                         LzxHuff *pre)
{
  U8 plens[20];
  unsigned i;
  int sym;

  for (i = 0; i < 20; i++) plens[i] = (U8)lzx_get(b, 4);
  if (b->err || lzx_build(pre, plens, 20) != 0) return 0;
  i = first;
  while (i < last) {
    sym = lzx_decode(b, pre);
    if (sym < 0) return 0;
    if (sym == 17) {
      unsigned run = 4 + lzx_get(b, 4);
      while (run-- && i < last) lens[i++] = 0;
    } else if (sym == 18) {
      unsigned run = 20 + lzx_get(b, 5);
      while (run-- && i < last) lens[i++] = 0;
    } else if (sym == 19) {
      unsigned run = 4 + lzx_get(b, 1);
      U8 v = i ? lens[i - 1] : 0;
      while (run-- && i < last) lens[i++] = v;
    } else {
      lens[i] = (U8)((lens[i] + 17 - sym) % 17);
      i++;
    }
    if (b->err) return 0;
  }
  return 1;
}

/* undo the E8 (relative call) translation on one 32 KB frame */
static void lzx_e8(U8 *p, unsigned n, U32 filesize)
{
  unsigned i = 0;
  while (i + 4 < n) {
    if (p[i] == 0xE8) {
      U32 abs = (U32)p[i + 1] | ((U32)p[i + 2] << 8) |
                ((U32)p[i + 3] << 16) | ((U32)p[i + 4] << 24);
      if (abs >= (U32)(-(int)i) && abs < filesize) {
        U32 rel = abs - i;
        p[i + 1] = (U8)rel;
        p[i + 2] = (U8)(rel >> 8);
        p[i + 3] = (U8)(rel >> 16);
        p[i + 4] = (U8)(rel >> 24);
      }
      i += 5;
    } else {
      i++;
    }
  }
}

typedef int (*CabWrite)(void *h, const U8 *p, U32 n);

typedef struct {
  U8  *win;
  U32  winSize;
  U32  pos;
  U8  *frame;
  U32  frameLen;
  U32  filesize;
  int  intel;          /* the stream announces 32 bit x86 data */
  int  e8used;         /* ... and the main tree can actually emit 0xE8 */
  void *wh;
  CabWrite wf;
  U64  produced;
  int  err;
} LzxOut;

static int lzx_flush_frame(LzxOut *o)
{
  if (o->frameLen) {
    if (o->intel && o->e8used) lzx_e8(o->frame, o->frameLen, o->filesize);
    if (o->wf && !o->wf(o->wh, o->frame, o->frameLen)) { o->err = 1; return 0; }
    o->produced += o->frameLen;
    o->frameLen = 0;
  }
  return 1;
}

static int lzx_put(LzxOut *o, U8 c)
{
  o->win[o->pos] = c;
  o->pos++;
  if (o->pos == o->winSize) o->pos = 0;
  o->frame[o->frameLen++] = c;
  if (o->frameLen == 32768) return lzx_flush_frame(o);
  return 1;
}

static int lzx_match(LzxOut *o, U32 dist, U32 len)
{
  if (!dist || dist > o->winSize) return 0;
  while (len--) {
    U32 from = (o->pos + o->winSize - dist) & (o->winSize - 1);
    if (!lzx_put(o, o->win[from])) return 0;
  }
  return 1;
}

static int cab_lzx_sink(void *h, const U8 *p, U32 n)
{
  struct { CabOut *out; CabAux *z; } *c = (void *)h;
  return cab_out_write(c->out, c->z, p, n);
}

static int cab_lzx(XArc *a, CabSrc *src, U32 winbits, CabOut *out, U64 *outp)
{
  LzxBits b;
  LzxOut o;
  LzxHuff main, lent, align, pre;
  U8 *mainLens = NULL, *lenLens = NULL, *alignLens = NULL;
  U32 nslots, mainSize, R0, R1, R2;
  int rc = 0;
  int first = 1;
  U64 startPos = 0;

  if (winbits < 15 || winbits > 21) {
    xf_set_error(a, "unsupported LZX window size");
    return 2;
  }
  /* position slot counts used by the LZX variant inside cabinets:
     15/16 -> 30, 17 -> 32, 18 -> 34, 19 -> 36, 20 -> 42, 21 -> 50 */
  nslots = (winbits == 20) ? 42 : (winbits == 21) ? 50 : winbits * 2;
  mainSize = 256 + nslots * 8;

  zx_memset(&b, 0, sizeof(b));
  zx_memset(&o, 0, sizeof(o));
  zx_memset(&main, 0, sizeof(main));
  zx_memset(&lent, 0, sizeof(lent));
  zx_memset(&align, 0, sizeof(align));
  zx_memset(&pre, 0, sizeof(pre));

  b.src = src;
  o.winSize = 1u << winbits;
  o.win = (U8 *)zx_zalloc(o.winSize);
  o.frame = (U8 *)zx_alloc(32768);
  {
    static struct { CabOut *out; CabAux *z; } wctx;
    wctx.out = out;
    wctx.z = (CabAux *)xf_aux(a);
    o.wh = &wctx;
  }
  o.wf = cab_lzx_sink;
  mainLens = (U8 *)zx_zalloc(LZX_MAIN_MAX);
  lenLens = (U8 *)zx_zalloc(249);
  alignLens = (U8 *)zx_zalloc(8);
  if (!o.win || !o.frame || !mainLens || !lenLens || !alignLens) {
    xf_set_error(a, "out of memory for the LZX window");
    rc = 2;
    goto done;
  }

  R0 = R1 = R2 = 1;

  for (;;) {
    U32 type, bsize;

    if (first) {
      first = 0;
      /* one flag: 1 means the folder holds 32 bit x86 code */
      if (lzx_get(&b, 1)) {
        o.filesize = lzx_get(&b, 16) << 16;
        o.filesize |= lzx_get(&b, 16);
        o.intel = 1;
      }
      if (b.err) { rc = 2; break; }
    }

    type = lzx_get(&b, 3);
    if (b.err) { rc = 1; break; }
    if (type == 0) { rc = 0; break; }
    if (type > 3) { rc = 2; break; }
    bsize = lzx_get(&b, 16) << 8;
    bsize |= lzx_get(&b, 8);
    if (b.err) { rc = 1; break; }

    if (type == 3) {
      U8 reps[12];
      lzx_align(&b);
      if (!src_bytes(src, reps, 12)) { rc = 1; break; }
      R0 = c32(reps); R1 = c32(reps + 4); R2 = c32(reps + 8);
      if (!R0 || !R1 || !R2 || R0 > o.winSize || R1 > o.winSize || R2 > o.winSize) {
        rc = 2;
        break;
      }
      while (bsize--) {
        U8 c;
        if (!src_bytes(src, &c, 1)) { rc = 1; break; }
        if (!lzx_put(&o, c)) { rc = 2; break; }
      }
      if (rc) break;
      continue;
    }

    if (type == 2) {
      unsigned i;
      for (i = 0; i < 8; i++) alignLens[i] = (U8)lzx_get(&b, 3);
      if (b.err || lzx_build(&align, alignLens, 8) < 0) { rc = 2; break; }
    }
    if (!lzx_read_lens(&b, mainLens, 0, 256, &pre)) { rc = 2; break; }
    if (!lzx_read_lens(&b, mainLens, 256, mainSize, &pre)) { rc = 2; break; }
    if (lzx_build(&main, mainLens, mainSize) < 0) { rc = 2; break; }
    if (mainLens[0xE8]) o.e8used = 1;
#ifdef LZX_TRACE
    {
      unsigned q;
      fprintf(stderr, "CMAINS %u", mainSize);
      for (q = 0; q < mainSize; q++) fprintf(stderr, " %d", mainLens[q]);
      fprintf(stderr, "\n");
    }
#endif
    if (!lzx_read_lens(&b, lenLens, 0, 249, &pre)) { rc = 2; break; }
#ifdef LZX_TRACE
    {
      unsigned q;
      fprintf(stderr, "CLENS");
      for (q = 0; q < 249; q++) fprintf(stderr, " %d", lenLens[q]);
      fprintf(stderr, "\n");
    }
#endif
    if (lzx_build(&lent, lenLens, 249) < 0) { rc = 2; break; }

    startPos = o.produced + o.frameLen;
    while ((o.produced + o.frameLen) - startPos < bsize) {
      int sym = lzx_decode(&b, &main);
#ifdef LZX_TRACE
      fprintf(stderr, "T %d %llu\n", sym, (unsigned long long)((o.produced + o.frameLen) - startPos));
#endif
      if (sym < 0) { rc = 2; break; }
      if (sym < 256) {
        if (!lzx_put(&o, (U8)sym)) { rc = 2; break; }
      } else {
        unsigned s = (unsigned)sym - 256;
        U32 len = s & 7;
        U32 slot = s >> 3;
        U32 dist;

        if (len == 7) {
          int x = lzx_decode(&b, &lent);
          if (x < 0) { rc = 2; break; }
          len += (U32)x;
        }
        len += 2;
        if (slot == 0) {
          dist = R0;
        } else if (slot == 1) {
          dist = R1; R1 = R0; R0 = dist;
        } else if (slot == 2) {
          dist = R2; R2 = R0; R0 = dist;
        } else {
          U32 eb = lzx_extra[slot];
          U32 v;
          if (type == 2 && eb > 3) {
            v = lzx_get(&b, (int)(eb - 3)) << 3;
            {
              int x = lzx_decode(&b, &align);
              if (x < 0) { rc = 2; break; }
              v |= (U32)x;
            }
          } else {
            v = lzx_get(&b, (int)eb);
          }
          /* the published slot bases are two higher than the distance the
             encoder actually measured; Microsoft's own decoder and every
             independent one subtract two here */
          dist = lzx_posbase[slot] - 2 + v;
          R2 = R1; R1 = R0; R0 = dist;
        }
        if (b.err) { rc = 2; break; }
#ifdef LZX_TRACE
        fprintf(stderr, "M %u %u %llu\n", dist, len, (unsigned long long)((o.produced + o.frameLen) - startPos));
#endif
        if (!lzx_match(&o, dist, len)) { rc = 2; break; }
      }
    }
    if (rc) break;
  }

done:
  if (!lzx_flush_frame(&o) && rc == 0) rc = 3;
  if (o.err) rc = 3;
  if (outp) *outp = o.produced;
  if (o.win) zx_free(o.win);
  if (o.frame) zx_free(o.frame);
  if (mainLens) zx_free(mainLens);
  if (lenLens) zx_free(lenLens);
  if (alignLens) zx_free(alignLens);
  return rc;
}

/* ------------------------------------------------------------- folder output */

static int cab_out_write(CabOut *o, CabAux *z, const U8 *p, U32 n)
{
  while (n) {
    U32 take;
    if (!o->open) {
      unsigned id;
      U64 start;
      if (o->cur >= o->n) { o->pos += n; return 1; }
      id = o->ent[o->cur];
      start = z->fi[z->file_of_ent[id]].uoff;
      if (o->pos < start) {
        U64 skip = start - o->pos;
        if (skip >= n) { o->pos += n; return 1; }
        o->pos += skip;
        p += (U32)skip;
        n -= (U32)skip;
      }
      o->end = start + z->fi[z->file_of_ent[id]].size;
      {
        const XEntry *e = xf_entry((XArc *)o->sink->owner, id);
        if (o->sink->open &&
            !o->sink->open(o->sink->h, id, e ? e->name : "file",
                           z->fi[z->file_of_ent[id]].size, e ? e->mtime : 0)) {
          o->cur++;
          o->pos = o->end;
          continue;
        }
      }
      o->open = 1;
    }
    if (o->pos >= o->end) {
      if (o->sink->close) o->sink->close(o->sink->h, 1);
      o->open = 0;
      o->cur++;
      continue;
    }
    take = n;
    if (o->pos + take > o->end) take = (U32)(o->end - o->pos);
    if (o->sink->write && !o->sink->write(o->sink->h, p, take)) { o->err = 1; return 0; }
    o->pos += take;
    p += take;
    n -= take;
  }
  return 1;
}

typedef struct {
  CabOut *out;
  CabAux *z;
  U8  dict[32768];      /* the last 32 KB of folder output */
  U32 dictLen;
  int err;
} MszipOut;

static int mszip_sink(void *h, const U8 *data, size_t n)
{
  MszipOut *m = (MszipOut *)h;
  U32 i;
  for (i = 0; i < (U32)n; i++) {
    if (m->dictLen == 32768) {
      zx_memmove(m->dict, m->dict + 1, 32767);
      m->dictLen = 32767;
    }
    m->dict[m->dictLen++] = data[i];
  }
  if (!cab_out_write(m->out, m->z, data, (U32)n)) { m->err = 1; return 0; }
  return 1;
}

/* ------------------------------------------------------------------- open */
int xf_cab_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U8 head[36];
  U32 coffFiles, nfo, nfi, flags, i;
  U32 reserve_cfh = 0, reserve_cff = 0, reserve_cfd = 0;
  U64 pos;
  CabAux *z;

  if (size < 36 || !zx_seek(f, 0) || zx_read(f, head, 36) != 36 ||
      !(head[0] == 'M' && head[1] == 'S' && head[2] == 'C' && head[3] == 'F')) {
    xf_set_error(a, "not a cabinet file");
    return 1;
  }
  coffFiles = c32(head + 16);
  nfo = c16(head + 26);
  nfi = c16(head + 28);
  flags = c16(head + 30);

  if (flags & 3) {
    xf_set_error(a, "multi volume cabinets are not supported");
    return 1;
  }
  pos = 36;
  if (flags & 4) {
    U8 r[4];
    if (!zx_seek(f, pos) || zx_read(f, r, 4) != 4) { xf_set_error(a, "truncated cabinet"); return 1; }
    reserve_cfh = c16(r);
    reserve_cff = r[2];
    reserve_cfd = r[3];
    pos += 4 + reserve_cfh;
  }
  if (nfo == 0 || nfo > 4096 || nfi > 65535) {
    xf_set_error(a, "bad cabinet header");
    return 1;
  }

  z = (CabAux *)zx_zalloc(sizeof(CabAux));
  if (!z) { xf_set_error(a, "out of memory"); return 1; }
  z->fo = (CabFolder *)zx_zalloc(sizeof(CabFolder) * nfo);
  z->fi = (CabFile *)zx_zalloc(sizeof(CabFile) * (nfi ? nfi : 1));
  z->file_of_ent = (unsigned *)zx_zalloc(sizeof(unsigned) * (nfi ? nfi : 1));
  if (!z->fo || !z->fi || !z->file_of_ent) {
    xf_set_error(a, "out of memory");
    return 1;
  }
  z->nfo = nfo;
  z->nfi = nfi;
  z->reserve_cfdata = reserve_cfd;
  xf_set_aux(a, z);

  for (i = 0; i < nfo; i++) {
    U8 r[8];
    if (!zx_seek(f, pos) || zx_read(f, r, 8) != 8) break;
    z->fo[i].off = c32(r);
    z->fo[i].nblocks = c16(r + 4);
    z->fo[i].method = c16(r + 6) & 0x0F;
    z->fo[i].winbits = (c16(r + 6) >> 8) & 0x1F;
    pos += 8 + reserve_cff;
  }
  if (i != nfo) { xf_set_error(a, "broken cabinet folder table"); return 1; }

  pos = coffFiles;
  for (i = 0; i < nfi; i++) {
    U8 r[16];
    char name[Z7X_PATH_MAX];
    U32 k = 0;
    U8 c = 0;
    int bad = 0;
    if (!zx_seek(f, pos) || zx_read(f, r, 16) != 16) break;
    pos += 16;
    for (;;) {
      if (!zx_seek(f, pos) || zx_read(f, &c, 1) != 1) { bad = 1; break; }
      pos++;
      if (!c) break;
      if (k + 1 < sizeof(name)) name[k++] = (c == '/') ? '\\' : (char)c;
    }
    name[k] = 0;
    if (bad || k == 0) break;
    z->fi[i].size = c32(r);
    z->fi[i].uoff = c32(r + 4);
    z->fi[i].folder = c16(r + 8);
    z->fi[i].mtime = xf_dos_time(c16(r + 10), c16(r + 12));
    z->fi[i].attrib = c16(r + 14);
    if (z->fi[i].folder >= nfo) continue;
    z->file_of_ent[z->nent] = i;
    xf_add_entry(a, name, z->fi[i].size, 0, z->fi[i].mtime, 0,
                 z->fi[i].attrib ? z->fi[i].attrib : 0x20, 0, 0);
    z->nent++;
  }
  if (z->nent == 0) {
    xf_set_error(a, "no readable files in this cabinet");
    return 0;
  }
  return 0;
}

/* --------------------------------------------------------------- extract all */
static int cmp_off(const CabAux *z, unsigned a, unsigned b)
{
  U64 x = z->fi[z->file_of_ent[a]].uoff, y = z->fi[z->file_of_ent[b]].uoff;
  return x < y;
}

int xf_cab_extract_all(XArc *a, XSink *sink, char **masks, unsigned n_masks)
{
  CabAux *z = (CabAux *)xf_aux(a);
  unsigned f, i;
  unsigned *ent = NULL;
  int rc = 0;
  unsigned done = 0, skipped = 0;

  if (!z) return 2;
  ent = (unsigned *)zx_alloc(sizeof(unsigned) * (z->nent ? z->nent : 1));
  if (!ent) { xf_set_error(a, "out of memory"); return 2; }
  if (sink) sink->owner = a;

  for (f = 0; f < z->nfo && !rc; f++) {
    unsigned n = 0;
    CabOut out;
    CabSrc src;

    for (i = 0; i < z->nent; i++) {
      const XEntry *e = xf_entry(a, i);
      if (!e || e->is_dir) continue;
      if (z->fi[z->file_of_ent[i]].folder != f) continue;
      if (!xf_mask_hit(e->name, masks, n_masks)) continue;
      ent[n++] = i;
    }
    if (!n) continue;
    if (z->fo[f].method != 0 && z->fo[f].method != 1 && z->fo[f].method != 3) {
      skipped++;
      continue;
    }
    /* empty members never appear in the stream, so create them up front */
    for (i = 0; i < n; i++) {
      unsigned id = ent[i];
      const XEntry *e = xf_entry(a, id);
      if (!z->fi[z->file_of_ent[id]].size) {
        if (sink->open && sink->open(sink->h, id, e ? e->name : "file", 0,
                                     e ? e->mtime : 0)) {
          if (sink->close) sink->close(sink->h, 1);
          done++;
        }
      }
    }
    {
      unsigned x, y;
      for (x = 1; x < n; x++) {
        unsigned v = ent[x];
        for (y = x; y > 0 && !cmp_off(z, ent[y - 1], v); y--) ent[y] = ent[y - 1];
        ent[y] = v;
      }
    }

    zx_memset(&src, 0, sizeof(src));
    zx_memset(&out, 0, sizeof(out));
    src.f = xf_file(a);
    src.next = z->fo[f].off;
    src.left = z->fo[f].nblocks;
    src.reserve = z->reserve_cfdata;
    out.sink = sink;
    out.ent = ent;
    out.n = n;

    if (z->fo[f].method == 0) {
      for (;;) {
        U32 nleft;
        if (src.pos >= src.len && !src_block(&src)) break;
        nleft = src.len - src.pos;
            if (!cab_out_write(&out, z, src.buf + src.pos, nleft)) { rc = 3; break; }
        src.pos = src.len;
      }
      if (src.err && !rc) { rc = 2; }
      done += out.cur;
    } else if (z->fo[f].method == 1) {
      MszipOut mo;
      zx_memset(&mo, 0, sizeof(mo));
      mo.out = &out;
      mo.z = z;
      for (;;) {
        U64 produced = 0;
        U32 used = 0;
        int r;
        if (src.pos >= src.len && !src_block(&src)) break;
        if (src.len < 2 || src.buf[0] != 'C' || src.buf[1] != 'K') {
          xf_set_error(a, "MSZIP block without a CK signature");
          rc = 2;
          break;
        }
        r = zx_inflate_mem(src.buf + 2, src.len - 2, mszip_sink, &mo,
                           &produced, &used, mo.dict, mo.dictLen);
        if (r != 0 || mo.err) {
          xf_set_error(a, "MSZIP block is corrupt");
          rc = (r == 3 || mo.err) ? 3 : 2;
          break;
        }
        src.pos = src.len;
      }
    } else if (z->fo[f].method == 3) {
      U64 produced = 0;
      int r = cab_lzx(a, &src, z->fo[f].winbits, &out, &produced);
      if (r != 0 && !rc) rc = (out.err ? 3 : r);
    } else {
      xf_set_error(a, "unsupported cabinet compression method");
      rc = 2;
    }

    if (out.open) {
      if (sink->close) sink->close(sink->h, rc == 0);
      out.open = 0;
    }
    done += out.cur;
    if (src.buf) zx_free(src.buf);
    if (rc) break;
  }
  zx_free(ent);
  if (!rc && !done && skipped)
    xf_set_error(a, "only Quantum compressed members are left; this build cannot decode them");
  return rc;
}
