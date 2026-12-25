/* fmt_lzh.c -- read-only LHA / LZH reader
 *
 * The container is a chain of small headers; levels 0, 1 and 2 are handled
 * (level 3, used by a couple of old Japanese archivers, is not).
 *
 * Compression methods:
 *   -lh0-            stored
 *   -lhd-            directory marker
 *   -lh4- -lh5-      LZSS + static Huffman, 4 KB / 8 KB window
 *   -lh6- -lh7-      LZSS + static Huffman, 32 KB / 64 KB window
 *
 * The four compressed methods share one decoder: a 16 bit block length
 * followed by three Huffman tables (C for literal/length, T for the code
 * length alphabet, P for positions), then a stream of symbols.  Only the
 * window size and the width of the position table length differ.
 *
 * Methods of the "old" family (-lh1-, -lh2-, -lh3-, -lz4-, -lz5-, -lzs-,
 * -pm0-/-pm2-) use unrelated codecs and are refused by name.
 */
#include "../xfmt.h"
#include <stdio.h>
#include <stdlib.h>

#define LZH_NC     510   /* literal/length alphabet */
#define LZH_NT     19    /* code length alphabet */
#define LZH_NPT    64    /* biggest position alphabet (64 KB windows) */
#define LZH_MAXLEN 16

typedef struct {
  U64 data;        /* offset of the packed stream */
  U32 csize;
  U32 usize;
  U32 dictbits;    /* 0 when stored */
  U32 method;      /* 0 stored, 1 lh4..lh7, 2 lh1/lh2, 3 lz5, 4 lzs, 5 pm2 */
  U32 lhark;       /* 1 = LHARK's own -lh7- variant (64 KB window) */
} LzhEnt;

typedef struct LzhAux_s {
  LzhEnt  *e;
  unsigned n;
  unsigned cap;
} LzhAux;

/* --------------------------------------------------------------- bit input */
typedef struct {
  const U8 *p;
  U32 len, pos;
  U32 buf;
  int cnt;
  int err;
} LzhBits;

static void lb_fill(LzhBits *b, int n)
{
  while (b->cnt < n) {
    U32 v = 0;
    if (b->pos < b->len) v = b->p[b->pos++];
    else b->err = 1;
    b->buf = (b->buf << 8) | v;
    b->cnt += 8;
  }
}

static U32 lb_peek(LzhBits *b, int n)
{
  if (n <= 0) return 0;
  lb_fill(b, n);
  return (b->buf >> (b->cnt - n)) & ((1u << n) - 1u);
}

static U32 lb_get(LzhBits *b, int n)
{
  U32 v = lb_peek(b, n);
  b->cnt -= n;
  return v;
}

static void lb_drop(LzhBits *b, int n) { lb_peek(b, n); b->cnt -= n; }

/* ----------------------------------------------------------- Huffman tables */
typedef struct {
  U32 count[LZH_MAXLEN + 1];
  U32 first[LZH_MAXLEN + 2];      /* first code of each length */
  U32 index[LZH_MAXLEN + 2];      /* offset into sym[] */
  U16 sym[LZH_NC];
} LzhTab;

static int lb_build(LzhTab *t, const U8 *len, unsigned n)
{
  unsigned i, l;
  U32 code = 0, k = 0;

  for (l = 0; l <= LZH_MAXLEN; l++) t->count[l] = 0;
  for (i = 0; i < n; i++) {
    if (len[i] > LZH_MAXLEN) return 0;
    t->count[len[i]]++;
  }
  t->count[0] = 0;
  for (l = 1; l <= LZH_MAXLEN; l++) {
    code = (code + t->count[l - 1]) << 1;
    t->first[l] = code;
    t->index[l] = k;
    k += t->count[l];
  }
  t->first[LZH_MAXLEN + 1] = 0xFFFFFFFFu;
  t->index[LZH_MAXLEN + 1] = k;
  {
    U32 next[LZH_MAXLEN + 1];
    for (l = 0; l <= LZH_MAXLEN; l++) next[l] = t->index[l];
    for (i = 0; i < n; i++) {
      unsigned L = len[i];
      if (!L) continue;
      if (next[L] >= LZH_NC) return 0;
      t->sym[next[L]++] = (U16)i;
    }
  }
  return 1;
}

static int lb_decode(LzhBits *b, const LzhTab *t)
{
  U32 code = 0;
  unsigned l;

  for (l = 1; l <= LZH_MAXLEN; l++) {
    code = (code << 1) | lb_get(b, 1);
    if (b->err) return -1;
    if (code - t->first[l] < t->count[l])
      return (int)t->sym[t->index[l] + (code - t->first[l])];
  }
  return -1;
}

/* ------------------------------------------------------------- LZH decoder */
typedef struct {
  LzhBits  bits;
  LzhTab   tabT, tabC, tabP;
  int      symT, symC;      /* single symbol tables, -1 = real table */
  U32      blockSize;
  U8      *win;
  U32      winSize, winMask, winPos;
  U64      produced;
  XSink   *sink;
  int      sinkErr;
  int      lhark;            /* LHARK's own -lh7- (64 KB window) */
} LzhDec;

static int lzh_read_tp(LzhDec *d, LzhTab *tab, unsigned num, int nbits, int spec)
{
  LzhBits *b = &d->bits;
  U8 lens[LZH_NPT];
  unsigned i, n;

  if (tab == &d->tabT || tab == &d->tabP) d->symT = -1;
  n = lb_get(b, nbits);
  if (b->err) return 0;
  if (n == 0) {
    U32 s = lb_get(b, nbits);
    if (b->err || s >= num) return 0;
    d->symT = (int)s;
    return 1;
  }
  if (n > num) return 0;

  for (i = 0; i < LZH_NPT; i++) lens[i] = 0;
  i = 0;
  do {
    U32 val = lb_peek(b, 16);
    U32 c = val >> 13;
    unsigned mov = 3;

    if (c == 7) {
      while (val & (1u << 12)) {
        val += val;
        c++;
        if (c > 16) return 0;
      }
      mov = c - 3;
    }
    lens[i++] = (U8)c;
    lb_drop(b, mov);
    if (b->err) return 0;
    if ((int)i == spec) i += lb_get(b, 2);
  } while (i < n);

  if (i > LZH_NPT) return 0;
  if (!lb_build(tab, lens, i)) return 0;
  return 1;
}

static int lzh_read_c(LzhDec *d)
{
  LzhBits *b = &d->bits;
  U8 lens[LZH_NC];
  unsigned i, n;

  n = lb_get(b, 9);
  if (b->err) return 0;
  if (n == 0) {
    U32 s = lb_get(b, 9);
    if (b->err || s >= LZH_NC) return 0;
    d->symC = (int)s;
    return 1;
  }
  if (n > LZH_NC) return 0;

  i = 0;
  do {
    int c;
    if (d->symT >= 0) c = d->symT;
    else {
      c = lb_decode(b, &d->tabT);
      if (c < 0) return 0;
    }
    if (c <= 2) {
      U32 run;
      if (c == 0) run = 1;
      else if (c == 1) { run = lb_get(b, 4) + 3; if (b->err) return 0; }
      else { run = lb_get(b, 9) + 20; if (b->err) return 0; }
      if (i + run > n) return 0;
      while (run--) lens[i++] = 0;
    } else {
      lens[i++] = (U8)(c - 2);
    }
  } while (i < n);

  while (i < LZH_NC) lens[i++] = 0;
  return lb_build(&d->tabC, lens, LZH_NC);
}

static int lzh_put(LzhDec *d, U8 v)
{
  d->win[d->winPos] = v;
  d->winPos = (d->winPos + 1) & d->winMask;
  d->produced++;
  /* a full window is streamed out at once; flushing on an exact multiple of
   * the window size instead would lose data whenever a copy straddles it */
  if (d->winPos == 0) {
    if (d->sink && d->sink->write && !d->sink->write(d->sink->h, d->win, d->winSize)) {
      d->sinkErr = 1;
      return 0;
    }
  }
  return 1;
}

static int lzh_copy(LzhDec *d, U32 dist, U32 len)
{
  U32 i;
  if (dist > d->winSize) return 0;
  for (i = 0; i < len; i++) {
    U8 v = d->win[(d->winPos - dist) & d->winMask];
    if (!lzh_put(d, v)) return 0;
  }
  return 1;
}

/* returns 0 ok, 2 data error */
static int lzh_decode(LzhEnt *e, const U8 *in, U32 inLen, XSink *sink, U64 usize)
{
  LzhDec d;
  int rc = 0;

  zx_memset(&d, 0, sizeof d);
  d.bits.p = in;
  d.bits.len = inLen;
  d.symT = -1;
  d.symC = -1;
  d.winSize = 1u << e->dictbits;
  d.winMask = d.winSize - 1;
  d.win = (U8 *)zx_zalloc(d.winSize);
  if (!d.win) return 2;
  d.sink = sink;
  d.sinkErr = 0;
  d.lhark = e->lhark;

  while (d.produced < usize && !rc) {
    U32 num;
    if (d.blockSize == 0) {
      U32 bs = lb_get(&d.bits, 16);
      if (d.bits.err || bs == 0) { rc = 2; break; }
      d.blockSize = bs;
      d.symT = -1;
      d.symC = -1;
      if (!lzh_read_tp(&d, &d.tabT, LZH_NT, 5, 3)) { rc = 2; break; }
      if (!lzh_read_c(&d)) { rc = 2; break; }
      {
        int pbit = d.lhark ? 6 : ((d.winSize <= 16384) ? 4 : 5);
        if (!lzh_read_tp(&d, &d.tabP, LZH_NPT, pbit, -1)) { rc = 2; break; }
      }
    }
    d.blockSize--;

    if (d.symC >= 0) num = (U32)d.symC;
    else {
      int c = lb_decode(&d.bits, &d.tabC);
      if (c < 0) { rc = 2; break; }
      num = (U32)c;
    }

    if (num < 256) {
      if (!lzh_put(&d, (U8)num)) { rc = 2; break; }
    } else {
      U32 len, dist, code;
      if (d.lhark) {
        /* LHARK codes copies differently from everyone else */
        if (num < 264) len = num - 256 + 3;
        else if (num < 288) {
          unsigned nlow = (num - 260) / 4;
          len = ((4u + (num % 4)) << nlow) + (U32)lb_get(&d.bits, (int)nlow) + 3;
        } else {
          len = 514;
        }
      } else {
        len = num - 256 + 3;
      }
      if (d.symT >= 0) code = (U32)d.symT;
      else {
        int t = lb_decode(&d.bits, &d.tabP);
        if (t < 0) { rc = 2; break; }
        code = (U32)t;
      }
      if (d.lhark) {
        if (code < 4) dist = code + 1;
        else {
          unsigned nlow = (code - 2) / 2;
          dist = ((2u + (code % 2)) << nlow) + (U32)lb_get(&d.bits, (int)nlow) + 1;
        }
        if (d.bits.err) { rc = 2; break; }
      } else {
        dist = code;
        if (dist > 1) {
          dist--;
          dist = (1u << dist) + lb_get(&d.bits, (int)dist);
          if (d.bits.err) { rc = 2; break; }
        }
        dist++;                    /* the field stores distance - 1 */
      }
      if (dist > d.winSize) { rc = 2; break; }
      if (len > usize - d.produced) {
        len = (U32)(usize - d.produced);
      }
      if (!lzh_copy(&d, dist, len)) { rc = 2; break; }
      if (d.bits.err) break;
    }
  }

  if (d.sinkErr) { zx_free(d.win); return 3; }
  /* flush the tail of the window */
  if (!rc && d.winPos && sink->write && !sink->write(sink->h, d.win, d.winPos)) {
    zx_free(d.win);
    return 3;
  }
  zx_free(d.win);
  return rc;
}

/* ------------------------------------------------------------ header parse */
static U32 l16(const U8 *p) { return (U32)p[0] | ((U32)p[1] << 8); }
static U32 l32(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

static U64 lzh_unix_time(U32 t)
{
  U64 v = (U64)t + 11644473600ull;
  return v * 10000000ull;
}

static int lzh_method(LzhEnt *e, const char *m, U32 lhark)
{
  if (m[0] != '-' || m[4] != '-') return 0;
  if (m[1] == 'l' && m[2] == 'h') {
    if (m[3] == '0') { e->method = 0; e->dictbits = 0; return 1; }
    if (m[3] == 'd') { e->method = 0; e->dictbits = 0; return 2; } /* dir */
    if (m[3] == '1') { e->method = 2; e->dictbits = 12; return 1; }
    if (m[3] == '2') { e->method = 2; e->dictbits = 13; return 1; }
    if (m[3] == '4') { e->method = 1; e->dictbits = 12; return 1; }
    if (m[3] == '5') { e->method = 1; e->dictbits = 13; return 1; }
    if (m[3] == '6') { e->method = 1; e->dictbits = 15; return 1; }
    if (m[3] == 'x') { e->method = 1; e->dictbits = 18; return 1; }  /* UNLHA32's -lhx- */
    if (m[3] == '7') {
      e->method = 1;
      e->dictbits = 16;
      if (lhark) e->lhark = 1;
      return 1;
    }
  }
  if (m[1] == 'p' && m[2] == 'm') {
    if (m[3] == '0') { e->method = 0; e->dictbits = 0; return 1; }  /* -pm0- is stored */
    if (m[3] == '2') { e->method = 5; e->dictbits = 13; return 1; }
  }
  if (m[1] == 'l' && m[2] == 'k') {
    if (m[3] == '7') { e->method = 1; e->dictbits = 16; e->lhark = 1; return 1; }
  }
  if (m[1] == 'l' && m[2] == 'z') {
    if (m[3] == '4') { e->method = 0; e->dictbits = 0; return 1; }  /* -lz4- is stored */
    if (m[3] == '5') { e->method = 3; e->dictbits = 12; return 1; }
    if (m[3] == 's') { e->method = 4; e->dictbits = 11; return 1; }
  }
  return -1;   /* recognised as LZH, but the method is not supported */
}

static int lzh_add(LzhAux *z, XArc *a, const char *name, U64 data, U32 csize, U32 usize,
                   U32 dictbits, U32 method, U32 lhark, U64 mtime, int is_dir, U32 attrib)
{
  LzhEnt *e;
  if (!attrib) attrib = is_dir ? 0x10 : 0x20;
  if (is_dir) attrib |= 0x10;

  if (z->n >= z->cap) {
    unsigned cap = z->cap ? z->cap * 2 : 32;
    LzhEnt *p = (LzhEnt *)zx_alloc(sizeof(LzhEnt) * cap);
    if (!p) return 0;
    if (z->e) {
      zx_memcpy(p, z->e, sizeof(LzhEnt) * z->n);
      zx_free(z->e);
    }
    z->e = p;
    z->cap = cap;
  }
  e = &z->e[z->n];
  e->data = data;
  e->csize = csize;
  e->usize = usize;
  e->dictbits = dictbits;
  e->method = method;
  e->lhark = lhark;

  if (!xf_add_entry(a, name, usize, csize, mtime, 0, attrib, is_dir, 0)) return 0;
  z->n++;
  return 1;
}

/* Read one header record.  The record length lives in the first one or two
 * bytes, but old writers disagreed about what it counts, so the extended
 * header chain is used to find the real end when there is one.
 *
 * Returns 0 ok, 1 end of archive, 2 malformed. */
static int lzh_read_hdr(ZxFile *f, U64 pos, U64 size, U8 **outp, U32 *totalp)
{
  U8 head[64];
  U32 probe, total, level;

  {
    U32 want;
    if (pos + 26 > size) return 1;
    want = (U32)((size - pos) < sizeof head ? (size - pos) : sizeof head);
    if (!zx_seek(f, pos) || zx_read(f, head, want) != want) return 1;
    if (want < sizeof head) {
      U32 k;
      for (k = want; k < sizeof head; k++) head[k] = 0;
    }
  }
  if (head[0] == 0 && head[1] == 0) return 1;
  if (!(head[2] == '-' && (head[3] == 'l' || head[3] == 'z' ||
                           head[3] == 'k' || head[3] == 'p') && head[6] == '-'))
    return 2;

  level = head[20];
  if (level == 2) {
    total = l16(head) & 0x7FFF;
    if (total < 24) return 2;
    /* walk the extended header chain: a few writers put the 00 00 terminator
     * outside the size field, so the real header is a couple of bytes longer */
    {
      U32 p = 24, k, end = 0;
      for (k = 0; k < 512; k++) {
        U8 e[2];
        U32 next;
        if (pos + p + 2 > size || !zx_seek(f, pos + p) || zx_read(f, e, 2) != 2) break;
        next = l16(e);
        if (!next) { end = p + 2; break; }
        if (next < 3) break;
        p += next;
      }
      if (end > total && end <= total + 4) total = end;
    }
  } else if (level == 0) {
    total = (U32)head[0] + 2;
  } else if (level == 1) {
    /* walk the extended header chain; each entry is [u16 size][u8 type][data] */
    U32 p = 25 + (U32)head[21];
    total = p;
    for (probe = 0; probe < 512; probe++) {
      U8 e[4];
      U32 next;
      if (pos + p + 2 > size || !zx_seek(f, pos + p) || zx_read(f, e, 2) != 2) break;
      next = l16(e);
      if (!next) { total = p + 2; break; }
      if (next < 3) break;
      p += next;
    }
  } else {
    return 2;
  }

  if (total < 26 || total > (1u << 20) || pos + total > size) return 2;
  {
    U8 *buf = (U8 *)zx_alloc(total);
    if (!buf) return 2;
    if (!zx_seek(f, pos) || zx_read(f, buf, total) != total) { zx_free(buf); return 2; }
    *outp = buf;
    *totalp = total;
  }
  return 0;
}

static void lzh_ext_scan(XArc *a, const U8 *h, U32 from, U32 total,
                         char *name, U32 nameCap, char *dirname, U32 dirCap,
                         U64 *mtime, U32 *attr)
{
  U32 p = from;
  (void)a;
  while (p + 2 <= total) {
    U32 next = l16(h + p);
    if (!next) break;
    if (next < 3 || p + next > total) break;
    {
      U32 type = h[p + 2];
      const U8 *d = h + p + 3;
      U32 dl = next - 3;
      if (type == 1 && dl < nameCap) {
        zx_memcpy(name, d, dl);
        name[dl] = 0;
      } else if (type == 2 && dl < dirCap) {
        zx_memcpy(dirname, d, dl);
        dirname[dl] = 0;
      } else if ((type == 0x50 || type == 0x54) && dl >= 4) {
        *mtime = lzh_unix_time(l32(d));
      } else if (type == 0x41 && dl >= 2) {
        *attr = l16(d);
      }
    }
    p += next;
  }
}

int xf_lzh_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U64 pos = 0;
  LzhAux *z;
  int found = 0;

  z = (LzhAux *)zx_zalloc(sizeof(LzhAux));
  if (!z) { xf_set_error(a, "out of memory"); return 1; }

  for (;;) {
    U8 *h = NULL;
    U32 total = 0, level, i;
    char method[6];
    char name[Z7X_PATH_MAX];
    char dirname[Z7X_PATH_MAX];
    U64 mtime = 0;
    U32 csize, usize, attr = 0, lhark_os = 0;
    LzhEnt probe;
    int mkind, is_dir = 0;
    U64 data;

    if (lzh_read_hdr(f, pos, size, &h, &total) != 0) break;

    zx_memcpy(method, h + 2, 5);
    method[5] = 0;
    csize = l32(h + 7);
    usize = l32(h + 11);
    level = h[20];
    name[0] = 0;
    dirname[0] = 0;

    if (level == 2) {
      mtime = lzh_unix_time(l32(h + 15));
      lzh_ext_scan(a, h, 24, total, name, sizeof name, dirname, sizeof dirname,
                   &mtime, &attr);
    } else {
      U32 pathLen = h[21];
      attr = h[19];
      mtime = xf_dos_time(l16(h + 15), l16(h + 17));
      if (22 + pathLen > total) { zx_free(h); break; }
      if (pathLen >= sizeof name) pathLen = sizeof name - 1;
      zx_memcpy(name, h + 22, pathLen);
      name[pathLen] = 0;
      if (level == 1) {
        U32 base = 2 + (U32)h[0];
        /* the byte after the header CRC identifies the creating tool */
        if (22 + pathLen + 2 < total && h[22 + pathLen + 2] == 0x20) lhark_os = 1;
        /* level 1 counts the extended headers inside the packed size */
        if (base < total) {
          U32 over = total - base;
          csize = (csize > over) ? csize - over : 0;
        }
        lzh_ext_scan(a, h, 25 + pathLen, total, name, sizeof name, dirname,
                     sizeof dirname, &mtime, &attr);
      }
    }

    if (dirname[0]) {
      char joined[Z7X_PATH_MAX];
      unsigned dl = (unsigned)zx_strlen(dirname), nl = (unsigned)zx_strlen(name);
      unsigned k;
      for (k = 0; k < dl; k++) if (dirname[k] == (char)0xFF) dirname[k] = '\\';
      if (dl + 1 + nl + 1 < sizeof joined) {
        zx_memcpy(joined, dirname, dl);
        joined[dl] = '\\';
        zx_memcpy(joined + dl + 1, name, nl);
        joined[dl + 1 + nl] = 0;
        zx_memcpy(name, joined, dl + 2 + nl);
      }
    }

    for (i = 0; name[i]; i++) if (name[i] == (char)0xFF) name[i] = '\\';

    zx_memset(&probe, 0, sizeof probe);
    mkind = lzh_method(&probe, method, lhark_os);
    if (mkind < 0) {
      zx_free(h);
      xf_set_error(a, "unsupported LHA compression method");
      return 1;
    }
    if (mkind == 2) is_dir = 1;
    if (is_dir) csize = 0;
    {
      unsigned n = (unsigned)zx_strlen(name);
      while (n && (name[n - 1] == '\\' || name[n - 1] == '/')) {
        name[--n] = 0;
        is_dir = 1;
      }
    }
    if (!name[0]) {
      /* a -lhd- record without a path is just a marker: skip it */
      zx_free(h);
      {
        U64 next = pos + total + csize;
        if (!total || next <= pos) break;
        pos = next;
      }
      if (pos > size) break;
      continue;
    }

    data = pos + total;
    if (!lzh_add(z, a, name, data, csize, usize, probe.dictbits, probe.method,
                 probe.lhark, mtime, is_dir, attr)) {
      zx_free(h);
      xf_set_error(a, "out of memory");
      return 1;
    }
    found = 1;
    pos = data + csize;
    zx_free(h);
    if (pos > size) break;
  }

  if (!found) { xf_set_error(a, "not an LHA archive"); return 1; }
  xf_set_aux(a, z);
  return 0;
}

int xf_lzh_extract(XArc *a, XSink *sink, unsigned idx)
{
  LzhAux *z = (LzhAux *)xf_aux(a);
  const XEntry *e = xf_entry(a, idx);
  LzhEnt *ze;
  U8 *buf;
  U32 csize;
  int rc;

  if (!z || idx >= z->n || !e) return 2;
  ze = &z->e[idx];
  if (e->is_dir) return 0;
  csize = ze->csize;
  if (!csize) return 0;
  buf = (U8 *)zx_alloc(csize);
  if (!buf) { xf_set_error(a, "out of memory"); return 2; }
  if (!zx_seek(xf_file(a), ze->data) || zx_read(xf_file(a), buf, csize) != csize) {
    zx_free(buf);
    xf_set_error(a, "truncated LHA member");
    return 2;
  }
  if (ze->method == 0) {
    int ok;
    ok = ze->usize ? sink->write(sink->h, buf, ze->usize < csize ? ze->usize : csize) : 1;
    zx_free(buf);
    return ok ? 0 : 3;
  }
  if (ze->method == 5)
    rc = xf_pm2_decode(buf, csize, sink, e->size);
  else if (ze->method == 2)
    rc = xf_lzh1_decode(buf, csize, ze->dictbits, sink, e->size);
  else if (ze->method == 3)
    rc = xf_lz5_decode(buf, csize, sink, e->size);
  else if (ze->method == 4)
    rc = xf_lzs_decode(buf, csize, sink, e->size);
  else
    rc = lzh_decode(ze, buf, csize, sink, e->size);
  zx_free(buf);
  if (rc) { xf_set_error(a, "corrupt LHA data"); return rc == 3 ? 3 : 2; }
  return 0;
}
