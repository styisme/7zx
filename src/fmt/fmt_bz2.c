/* fmt_bz2.c -- bzip2 decoder (Huffman -> MTF+RLE2 -> BWT -> RLE1)
 *
 * Ported from the format description; the CRC32 stored in every block is
 * verified, which doubles as a self check for the BWT/RLE stages.
 */
#include "../xfmt.h"

#define BZ_MAX_GROUPS    6
#define BZ_MAX_ALPHA     258
#define BZ_MAX_CODE_LEN  23
#define BZ_RUNA          0
#define BZ_RUNB          1

typedef struct {
  ZxFile *f;
  U8  buf[1 << 16];
  size_t len, pos;
  U64 bb;
  int bc;
  int eof;
} BR;

static int br_byte(BR *b, U8 *c)
{
  if (b->pos >= b->len) {
    b->pos = 0;
    b->len = zx_read(b->f, b->buf, sizeof(b->buf));
    if (!b->len) { b->eof = 1; return 0; }
  }
  *c = b->buf[b->pos++];
  return 1;
}

static int br_bits(BR *b, int n, U32 *v)
{
  U64 mask;
  while (b->bc < n) {
    U8 c;
    if (!br_byte(b, &c)) return 0;
    b->bb = (b->bb << 8) | c;
    b->bc += 8;
  }
  mask = (n == 64) ? ~0ULL : ((1ULL << n) - 1ULL);
  *v = (U32)((b->bb >> (b->bc - n)) & mask);
  b->bc -= n;
  /* drop the bits we just returned, otherwise stale bits leak back in on the
   * next refill (the buffer is shifted left, so they would climb into view) */
  b->bb &= (b->bc >= 64) ? ~0ULL : ((1ULL << b->bc) - 1ULL);
  return 1;
}

/* ---------------------------------------------------------------- crc32 */
static U32 g_bz_crc[256];
static int g_bz_crc_ready;

static void bz_crc_init(void)
{
  U32 i, j, c;
  if (g_bz_crc_ready) return;
  for (i = 0; i < 256; i++) {
    c = i << 24;
    for (j = 0; j < 8; j++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : (c << 1);
    g_bz_crc[i] = c;
  }
  g_bz_crc_ready = 1;
}

static U32 bz_crc(U32 crc, const U8 *p, size_t n)
{
  size_t i;
  for (i = 0; i < n; i++)
    crc = (crc << 8) ^ g_bz_crc[((crc >> 24) ^ p[i]) & 0xFF];
  return crc;
}

/* ------------------------------------------------------- huffman decoding */
typedef struct {
  U32 limit[BZ_MAX_CODE_LEN + 2];
  U32 base[BZ_MAX_CODE_LEN + 2];
  U32 perm[BZ_MAX_ALPHA];
  U32 minLen, maxLen;
} Huf;

static void huf_build(Huf *h, const U8 *length, U32 alphaSize)
{
  U32 i, j, pp, vec;
  h->minLen = 32;
  h->maxLen = 0;
  for (i = 0; i < alphaSize; i++) {
    if (length[i] > h->maxLen) h->maxLen = length[i];
    if (length[i] < h->minLen) h->minLen = length[i];
  }
  pp = 0;
  for (i = h->minLen; i <= h->maxLen; i++)
    for (j = 0; j < alphaSize; j++)
      if (length[j] == i) h->perm[pp++] = j;
  for (i = 0; i < BZ_MAX_CODE_LEN + 2; i++) { h->base[i] = 0; h->limit[i] = 0; }
  for (i = 0; i < alphaSize; i++) h->base[length[i] + 1]++;
  for (i = 1; i < BZ_MAX_CODE_LEN + 2; i++) h->base[i] += h->base[i - 1];
  vec = 0;
  for (i = h->minLen; i <= h->maxLen; i++) {
    vec += (h->base[i + 1] - h->base[i]);
    h->limit[i] = vec - 1;
    vec <<= 1;
  }
  for (i = h->minLen + 1; i <= h->maxLen; i++)
    h->base[i] = ((h->limit[i - 1] + 1) << 1) - h->base[i];
}

static int huf_decode(BR *b, const Huf *h, U32 *sym)
{
  U32 zn = h->minLen, zvec, bit;
  if (!br_bits(b, (int)zn, &zvec)) return 0;
  while (zvec > h->limit[zn]) {
    zn++;
    if (zn > h->maxLen + 1) return 0;
    if (!br_bits(b, 1, &bit)) return 0;
    zvec = (zvec << 1) | bit;
  }
  *sym = h->perm[zvec - h->base[zn]];
  return 1;
}

/* ------------------------------------------------------------- RLE1 stage */
typedef struct {
  XSink *sink;
  U8  out[8192];
  U32 olen;
  int run;          /* how many equal bytes seen in a row (max 3 tracked) */
  U8  last;
  int pending;      /* 1 = the next byte is a run length */
  U64 produced;
  U32 crc;
  int err;
} Rle1;

static int rle_flush(Rle1 *r)
{
  if (r->olen) {
    r->crc = bz_crc(r->crc, r->out, r->olen);
    r->produced += r->olen;
    if (r->sink && r->sink->write && !r->sink->write(r->sink->h, r->out, r->olen)) {
      r->err = 1;
      return 0;
    }
    r->olen = 0;
  }
  return 1;
}

static int rle_put(Rle1 *r, U8 c)
{
  r->out[r->olen++] = c;
  if (r->olen == sizeof(r->out)) return rle_flush(r);
  return 1;
}

/* one byte of the BWT output goes through the RLE1 state machine */
static int rle1_feed(Rle1 *r, U8 c)
{
  if (r->pending) {
    int n = c;
    r->pending = 0;
    r->run = 0;
    while (n--) if (!rle_put(r, r->last)) return 0;
    return 1;
  }
  if (!rle_put(r, c)) return 0;
  if (r->run > 0 && c == r->last) {
    r->run++;
    if (r->run == 4) { r->pending = 1; r->run = 0; }
  } else {
    r->run = 1;
    r->last = c;
  }
  return 1;
}

/* ------------------------------------------------------------ block decode */
static int bz_block(XArc *a, BR *b, Rle1 *rle, U32 *blockCrc)
{
  U8 inUse16[16];
  U8 inUse[256];
  U8 seqToUnseq[256];
  U8 yy[256];
  U8 lens[BZ_MAX_GROUPS][BZ_MAX_ALPHA];
  Huf huf[BZ_MAX_GROUPS];
  U8  selector[BZ_MAX_ALPHA * 64];
  U32 nSelectors = 0, nGroups = 0, nInUse = 0, alphaSize, EOB;
  U32 origPtr = 0, i, j, k, v, u;
  U32 *tt = NULL;
  U32 nblock = 0;
  int rc = 2;

  if (!br_bits(b, 32, blockCrc)) return 1;
  if (!br_bits(b, 1, &v)) return 1;
  if (v) return 2;                        /* randomised blocks are obsolete */
  if (!br_bits(b, 24, &origPtr)) return 1;

  for (i = 0; i < 16; i++) {
    if (!br_bits(b, 1, &v)) return 1;
    inUse16[i] = (U8)v;
  }
  for (i = 0; i < 256; i++) inUse[i] = 0;
  for (i = 0; i < 16; i++) if (inUse16[i])
    for (j = 0; j < 16; j++) {
      if (!br_bits(b, 1, &v)) return 1;
      if (v) inUse[i * 16 + j] = 1;
    }
  for (i = 0; i < 256; i++) if (inUse[i]) seqToUnseq[nInUse++] = (U8)i;
  if (!nInUse) return 2;
  for (i = 0; i < nInUse; i++) yy[i] = (U8)i;

  if (!br_bits(b, 3, &nGroups)) return 1;
  if (nGroups < 2 || nGroups > BZ_MAX_GROUPS) return 2;
  if (!br_bits(b, 15, &nSelectors)) return 1;
  if (nSelectors < 1 || nSelectors > 18002) return 2;
  {
    U8 mtf[BZ_MAX_GROUPS];
    for (i = 0; i < BZ_MAX_GROUPS; i++) mtf[i] = (U8)i;
    for (i = 0; i < nSelectors; i++) {
      U32 unary = 0, bit = 0;
      U8 v;
      int k2;
      for (;;) {
        if (!br_bits(b, 1, &bit)) return 1;
        if (!bit) break;
        unary++;
        if (unary >= nGroups) return 2;
      }
      v = mtf[unary];
      for (k2 = (int)unary; k2 > 0; k2--) mtf[k2] = mtf[k2 - 1];
      mtf[0] = v;
      selector[i] = v;
    }
  }
  for (i = 0; i < nGroups; i++) {
    if (!br_bits(b, 5, &v)) return 1;
    for (j = 0; j < nInUse + 2; j++) {
      for (;;) {
        if (!br_bits(b, 1, &u)) return 1;
        if (!u) break;
        if (!br_bits(b, 1, &u)) return 1;
        if (u) { if (v == 0) return 2; v--; } else { if (v == BZ_MAX_CODE_LEN) return 2; v++; }
      }
      lens[i][j] = (U8)v;
    }
    huf_build(&huf[i], lens[i], nInUse + 2);
  }

  alphaSize = nInUse + 2;
  EOB = nInUse + 1;
  tt = (U32 *)zx_alloc(sizeof(U32) * (100000 * 9 + 16));
  if (!tt) return 2;

  {
    U32 groupNo = 0, groupPos = 0, nextSym, es, N;
    U32 selIdx = 0;
    for (;;) {
      if (groupPos == 0) {
        groupPos = 50;
        if (selIdx >= nSelectors) { rc = 2; goto done; }
        groupNo = selector[selIdx++];
        if (groupNo >= nGroups) { rc = 2; goto done; }
      }
      groupPos--;
      if (!huf_decode(b, &huf[groupNo], &nextSym)) { rc = 1; goto done; }
      if (nextSym == EOB) break;
      if (nextSym == BZ_RUNA || nextSym == BZ_RUNB) {
        es = (U32)-1;
        N = 1;
        do {
          es += (nextSym == BZ_RUNA ? 1u : 2u) * N;
          N *= 2;
          if (nblock + es > 100000 * 9 + 16) { rc = 2; goto done; }
          if (groupPos == 0) {
            groupPos = 50;
            if (selIdx >= nSelectors) { rc = 2; goto done; }
            groupNo = selector[selIdx++];
            if (groupNo >= nGroups) { rc = 2; goto done; }
          }
          groupPos--;
          if (!huf_decode(b, &huf[groupNo], &nextSym)) { rc = 1; goto done; }
        } while (nextSym == BZ_RUNA || nextSym == BZ_RUNB);
        es++;
        if (es > 0) {
          U8 uc = seqToUnseq[yy[0]];
          if (es > 100000u * 9u) { rc = 2; goto done; }
          if (nblock + es > 100000 * 9 + 16) { rc = 2; goto done; }
          while (es--) tt[nblock++] = uc;
        }
        /* the symbol that ended the run is handled by the next iteration */
        if (nextSym == EOB) break;
        /* fall through to decode it as a normal symbol without re-reading */
        if (nextSym > 0 && nextSym <= nInUse) {
          U32 jj = nextSym - 1;
          U8 uc = yy[jj];
          while (jj > 0) { yy[jj] = yy[jj - 1]; jj--; }
          yy[0] = uc;
          if (nblock >= 900000u) { rc = 2; goto done; }
          tt[nblock++] = seqToUnseq[uc];
        } else if (nextSym == 0) {
          if (nblock >= 900000u) { rc = 2; goto done; }
          tt[nblock++] = seqToUnseq[yy[0]];
        }
        continue;
      }
      if (nextSym == 0 || nextSym > nInUse) { rc = 2; goto done; }
      {
        U32 jj = nextSym - 1;
        U8 uc = yy[jj];
        while (jj > 0) { yy[jj] = yy[jj - 1]; jj--; }
        yy[0] = uc;
        tt[nblock++] = seqToUnseq[uc];
      }
    }
  }
  if (nblock == 0) { rc = 2; goto done; }
  if (origPtr >= nblock) { rc = 2; goto done; }

  /* inverse BWT */
  {
    U32 cnt[256];
    U32 *T = (U32 *)zx_alloc(sizeof(U32) * nblock);
    U32 pos = 0;
    if (!T) { rc = 2; goto done; }
    for (i = 0; i < 256; i++) cnt[i] = 0;
    for (i = 0; i < nblock; i++) cnt[(U8)tt[i]]++;
    for (i = 0, k = 0; i < 256; i++) { U32 c = cnt[i]; cnt[i] = k; k += c; }
    for (i = 0; i < nblock; i++) {
      U8 c = (U8)tt[i];
      T[cnt[c]++] = i;
    }
    /* the last column read in row order gives the string backwards */
    {
      U8 *S = (U8 *)zx_alloc(nblock);
      if (!S) { zx_free(T); rc = 2; goto done; }
      pos = origPtr;
      for (i = 0; i < nblock; i++) {
        pos = T[pos];
        S[i] = (U8)tt[pos];
      }
      for (i = 0; i < nblock; i++) {
        if (!rle1_feed(rle, S[i])) { zx_free(S); zx_free(T); rc = 3; goto done; }
      }
      zx_free(S);
    }
    zx_free(T);
  }
  rc = 0;

done:
  zx_free(tt);
  return rc;
}

int xf_bz2_extract(XArc *a, XSink *sink, unsigned idx)
{
  BR b;
  Rle1 rle;
  XArc *src = a;
  char hdr[4];
  U8 level;
  int rc = 0, done = 0;
  U32 combined = 0;
  U64 out0;

  (void)idx;
  bz_crc_init();
  zx_memset(&b, 0, sizeof(b));
  zx_memset(&rle, 0, sizeof(rle));
  b.f = xf_file(a);
  rle.sink = sink;
  rle.crc = 0xFFFFFFFFu;
  if (!zx_seek(b.f, 0)) return 2;
  if (!br_byte(&b, (U8 *)&hdr[0]) || !br_byte(&b, (U8 *)&hdr[1]) ||
      !br_byte(&b, (U8 *)&hdr[2])) return 2;
  if (hdr[0] != 'B' || hdr[1] != 'Z' || hdr[2] != 'h') return 2;
  if (!br_byte(&b, &level)) return 2;
  if (level < '1' || level > '9') return 2;

  combined = 0;
  while (!done) {
    U32 hi = 0, lo = 0, blockCrc = 0;
    U64 m;
    if (!br_bits(&b, 24, &hi) || !br_bits(&b, 24, &lo)) { rc = 1; break; }
    m = ((U64)hi << 24) | (U64)lo;
    if (m == 0x177245385090ULL) {
      U32 c;
      if (!br_bits(&b, 32, &c)) { rc = 1; break; }
      if (combined != c) { xf_set_error(a, "bzip2 stream CRC mismatch"); rc = 2; }
      done = 1;
      break;
    }
    if (m != 0x314159265359ULL) {
      xf_set_error(a, "not a bzip2 block");
      rc = 2;
      break;
    }
    rle.crc = 0xFFFFFFFFu;
    rc = bz_block(a, &b, &rle, &blockCrc);
    if (rc != 0) break;
    if (!rle_flush(&rle)) { rc = 3; break; }
    if ((rle.crc ^ 0xFFFFFFFFu) != blockCrc) {
      xf_set_error(a, "bzip2 block CRC mismatch");
      rc = 2;
      break;
    }
    combined = ((combined << 1) | (combined >> 31)) ^ blockCrc;
  }
  rle_flush(&rle);
  if (rle.err) rc = 3;
  out0 = rle.produced;
  if (rc == 0 && xf_arc_count(src) == 1) {
    XArc *m = src;
    (void)m;
  }
  (void)out0;
  return rc;
}
