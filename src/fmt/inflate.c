/* inflate.c -- raw DEFLATE (RFC1951) decoder
 *
 * Bit-by-bit canonical Huffman decoding, in the spirit of zlib's "puff"
 * reference decoder: correctness and size over speed.  Output goes through a
 * 32 KB sliding window so back references work, and every byte is forwarded
 * through a small flush buffer.
 */
#include "../xfmt.h"

typedef struct {
  ZxFile *f;
  const U8 *mem;               /* memory source (MSZIP in a CAB block) */
  U32     memLen, memPos;
  U8      buf[1 << 16];
  size_t  len, pos;
  U32     bitbuf;
  int     bitcnt;
  U64     fed;                 /* bytes pulled from the file */
  U8      pre[64];
  size_t  preLen, prePos;
  int     eof;
} Bits;

typedef struct {
  InfSink s;
  void   *h;
  U8      win[32768];
  U32     wpos;
  U8      out[8192];
  U32     olen;
  U64     produced;
  int     err;
} Out;

static int next_byte(Bits *b, U8 *out)
{
  if (b->mem) {
    if (b->memPos >= b->memLen) { b->eof = 1; return 0; }
    *out = b->mem[b->memPos++];
    b->fed++;
    return 1;
  }
  if (b->prePos < b->preLen) { *out = b->pre[b->prePos++]; return 1; }
  if (b->pos >= b->len) {
    b->pos = 0;
    b->len = zx_read(b->f, b->buf, sizeof(b->buf));
    if (!b->len) { b->eof = 1; return 0; }
  }
  *out = b->buf[b->pos++];
  b->fed++;
  return 1;
}

static void fill_bits(Bits *b, int need)
{
  while (b->bitcnt < need) {
    U8 c;
    if (!next_byte(b, &c)) return;
    b->bitbuf |= (U32)c << b->bitcnt;
    b->bitcnt += 8;
  }
}

static int getbits(Bits *b, int n, U32 *v)
{
  fill_bits(b, n);
  if (b->bitcnt < n) return 0;
  *v = b->bitbuf & ((1u << n) - 1u);
  b->bitbuf >>= n;
  b->bitcnt -= n;
  return 1;
}

static int getbit(Bits *b, U32 *v)
{
  U32 x;
  if (!getbits(b, 1, &x)) return 0;
  *v = x;
  return 1;
}

/* ------------------------------------------------------------- huffman */
#define MAXBITS 15
typedef struct {
  short count[MAXBITS + 1];
  short symbol[288];
} Huff;

static int huff_build(Huff *h, const U8 *lengths, int n)
{
  int sym, len, left;
  short offs[MAXBITS + 1];
  for (len = 0; len <= MAXBITS; len++) h->count[len] = 0;
  for (sym = 0; sym < n; sym++) h->count[lengths[sym]]++;
  if (h->count[0] == n) return 0;              /* no codes: fine */
  left = 1;
  for (len = 1; len <= MAXBITS; len++) {
    left <<= 1;
    left -= h->count[len];
    if (left < 0) return -1;                   /* over-subscribed */
  }
  offs[1] = 0;
  for (len = 1; len < MAXBITS; len++) offs[len + 1] = offs[len] + h->count[len];
  for (sym = 0; sym < n; sym++)
    if (lengths[sym]) h->symbol[offs[lengths[sym]]++] = (short)sym;
  return left;
}

static int huff_decode(Bits *b, const Huff *h)
{
  int len, code = 0, first = 0, index = 0;
  for (len = 1; len <= MAXBITS; len++) {
    U32 bit;
    if (!getbit(b, &bit)) return -1;
    code |= (int)bit;
    {
      int count = h->count[len];
      if (code - count < first) return h->symbol[index + (code - first)];
      index += count;
      first += count;
      first <<= 1;
      code <<= 1;
    }
  }
  return -1;
}

/* ------------------------------------------------------------ output side */
static int flush_out(Out *o)
{
  if (o->olen) {
    if (o->s && !o->s(o->h, o->out, o->olen)) { o->err = 1; return 0; }
    o->olen = 0;
  }
  return 1;
}

static int put_byte(Out *o, U8 b)
{
  o->win[o->wpos++ & 32767u] = b;
  o->out[o->olen++] = b;
  o->produced++;
  if (o->olen == sizeof(o->out)) return flush_out(o);
  return 1;
}

static const short len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19,
  23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const short len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
  2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const short dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65,
  97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
  12289, 16385, 24577 };
static const short dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
  6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int codes(Bits *b, Out *o, const Huff *lencode, const Huff *distcode)
{
  for (;;) {
    int sym = huff_decode(b, lencode);
    if (sym < 0) return 2;
    if (sym < 256) {
      if (!put_byte(o, (U8)sym)) return 3;
    } else if (sym == 256) {
      return 0;
    } else {
      U32 extra = 0;
      int len, dsym, dist;
      sym -= 257;
      if (sym >= 29) return 2;
      len = len_base[sym];
      if (len_extra[sym] && !getbits(b, len_extra[sym], &extra)) return 1;
      len += (int)extra;
      dsym = huff_decode(b, distcode);
      if (dsym < 0 || dsym >= 30) return 2;
      dist = dist_base[dsym];
      extra = 0;
      if (dist_extra[dsym] && !getbits(b, dist_extra[dsym], &extra)) return 1;
      dist += (int)extra;
      while (len--) {
        if (!put_byte(o, o->win[(o->wpos - (U32)dist) & 32767u])) return 3;
      }
    }
  }
}

static int fixed_blocks(Bits *b, Out *o)
{
  Huff lencode, distcode;
  U8 lengths[288];
  int i;
  for (i = 0; i < 144; i++) lengths[i] = 8;
  for (; i < 256; i++) lengths[i] = 9;
  for (; i < 280; i++) lengths[i] = 7;
  for (; i < 288; i++) lengths[i] = 8;
  huff_build(&lencode, lengths, 288);
  for (i = 0; i < 30; i++) lengths[i] = 5;
  huff_build(&distcode, lengths, 30);
  return codes(b, o, &lencode, &distcode);
}

static int dynamic_blocks(Bits *b, Out *o)
{
  static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12,
    3, 13, 2, 14, 1, 15 };
  U8 lengths[320];
  Huff lencode, distcode;
  U32 nlen, ndist, ncode, v;
  int i, rc;

  if (!getbits(b, 5, &v)) return 1;
  nlen = v + 257;
  if (!getbits(b, 5, &v)) return 1;
  ndist = v + 1;
  if (!getbits(b, 4, &v)) return 1;
  ncode = v + 4;
  if (nlen > 286 || ndist > 30) return 2;
  for (i = 0; i < 19; i++) lengths[order[i]] = 0;
  for (i = 0; i < (int)ncode; i++) {
    if (!getbits(b, 3, &v)) return 1;
    lengths[order[i]] = (U8)v;
  }
  if (huff_build(&lencode, lengths, 19) != 0) return 2;
  i = 0;
  while (i < (int)(nlen + ndist)) {
    int sym = huff_decode(b, &lencode);
    if (sym < 0) return 2;
    if (sym < 16) {
      lengths[i++] = (U8)sym;
    } else {
      int rep, val = 0;
      if (sym == 16) {
        if (i == 0) return 2;
        val = lengths[i - 1];
        if (!getbits(b, 2, &v)) return 1;
        rep = 3 + (int)v;
      } else if (sym == 17) {
        if (!getbits(b, 3, &v)) return 1;
        rep = 3 + (int)v;
      } else {
        if (!getbits(b, 7, &v)) return 1;
        rep = 11 + (int)v;
      }
      if (i + rep > (int)(nlen + ndist)) return 2;
      while (rep--) lengths[i++] = (U8)val;
    }
  }
  if (lengths[256] == 0) return 2;
  if (huff_build(&lencode, lengths, (int)nlen) != 0) return 2;
  if (huff_build(&distcode, lengths + nlen, (int)ndist) != 0) return 2;
  rc = codes(b, o, &lencode, &distcode);
  return rc;
}

/* the shared block loop: 0 ok, 1 truncated, 2 bad, 3 sink refused */
static int inflate_loop(Bits *b, Out *o)
{
  int last = 0, rc = 0;
  while (!last) {
    U32 v, type;
    if (!getbits(b, 1, &v)) { rc = 1; break; }
    last = (int)v;
    if (!getbits(b, 2, &v)) { rc = 1; break; }
    type = v;
    if (type == 0) {                                  /* stored */
      U32 len, nlen;
      b->bitbuf >>= (b->bitcnt & 7);
      b->bitcnt -= (b->bitcnt & 7);
      if (!getbits(b, 16, &len) || !getbits(b, 16, &nlen)) { rc = 1; break; }
      if ((len ^ 0xFFFFu) != nlen) { rc = 2; break; }
      while (len--) {
        U32 c;
        if (!getbits(b, 8, &c)) { rc = 1; break; }
        if (!put_byte(o, (U8)c)) { rc = 3; break; }
      }
      if (rc) break;
    } else if (type == 1) {
      rc = fixed_blocks(b, o);
      if (rc) break;
    } else if (type == 2) {
      rc = dynamic_blocks(b, o);
      if (rc) break;
    } else {
      rc = 2;
      break;
    }
  }
  flush_out(o);
  return rc;
}

/* MSZIP: one deflate stream per CFDATA block, the 32 KB history of the
 * previous blocks acts as the preset dictionary.  Input is in memory. */
int zx_inflate_mem(const U8 *in, U32 inLen, InfSink s, void *h,
                   U64 *produced, U32 *used, const U8 *dict, U32 dictLen)
{
  Bits b;
  Out o;
  int rc;

  zx_memset(&b, 0, sizeof(b));
  zx_memset(&o, 0, sizeof(o));
  b.mem = in;
  b.memLen = inLen;
  o.s = s;
  o.h = h;
  if (dict && dictLen) {
    if (dictLen > 32768) { dict += dictLen - 32768; dictLen = 32768; }
    zx_memcpy(o.win, dict, dictLen);
    o.wpos = dictLen;
  }
  rc = inflate_loop(&b, &o);
  if (o.err) rc = 3;
  if (produced) *produced = o.produced;
  if (used) {
    U32 left = (U32)(b.bitcnt / 8);
    *used = b.memPos >= left ? b.memPos - left : 0;
  }
  return rc;
}

/* returns 0 ok, 1 truncated, 2 bad data, 3 sink refused */
int zx_inflate_raw(ZxFile *f, InfSink s, void *h, U64 *produced, U64 *consumed,
                   const U8 *pre, size_t preLen)
{
  Bits b;
  Out o;
  int last = 0, rc = 0;
  U64 fed_start;

  zx_memset(&b, 0, sizeof(b));
  zx_memset(&o, 0, sizeof(o));
  b.f = f;
  o.s = s;
  o.h = h;
  if (pre && preLen) {
    if (preLen > sizeof(b.pre)) preLen = sizeof(b.pre);
    zx_memcpy(b.pre, pre, preLen);
    b.preLen = preLen;
  }
  fed_start = 0;

  while (!last) {
    U32 v, type;
    if (!getbits(&b, 1, &v)) { rc = 1; break; }
    last = (int)v;
    if (!getbits(&b, 2, &v)) { rc = 1; break; }
    type = v;
    if (type == 0) {                                  /* stored */
      U32 len, nlen;
      /* align to the next byte boundary: the low bits of bitbuf are always
       * the earliest ones, so shifting them out drops the partial byte */
      b.bitbuf >>= (b.bitcnt & 7);
      b.bitcnt -= (b.bitcnt & 7);
      if (!getbits(&b, 16, &len) || !getbits(&b, 16, &nlen)) { rc = 1; break; }
      if ((len ^ 0xFFFFu) != nlen) { rc = 2; break; }
      while (len--) {
        U32 c;
        if (!getbits(&b, 8, &c)) { rc = 1; break; }
        if (!put_byte(&o, (U8)c)) { rc = 3; break; }
      }
      if (rc) break;
    } else if (type == 1) {
      rc = fixed_blocks(&b, &o);
      if (rc) break;
    } else if (type == 2) {
      rc = dynamic_blocks(&b, &o);
      if (rc) break;
    } else {
      rc = 2;
      break;
    }
  }
  flush_out(&o);
  if (o.err) rc = 3;
  if (produced) *produced = o.produced;
  if (consumed) {
    /* bytes pulled from the file minus whole bytes still sitting in bitbuf */
    U64 left = (U64)(b.bitcnt / 8);
    *consumed = (b.fed + (U64)b.prePos) - left;
  }
  (void)fed_start;
  return rc;
}
