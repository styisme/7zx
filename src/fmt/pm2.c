/* pm2.c -- PMarc -pm2- decoder
 *
 * PMarc is the MSX branch of the LHA family: the literal is not stored as a
 * byte but as a distance inside a 256 entry "recently used" chain, and the
 * LZ77 step is coded with Huffman tables that are rebuilt every 1, 2, 4 and
 * then every 4 KB of output.  The 8 KB history ring starts out filled with
 * spaces, exactly like the original tool.
 *
 * Decompression only, self contained, no CRT.
 */
#include "../xfmt.h"

#define PM2_RING      8192
#define PM2_OUT       256                  /* longest single copy */
#define PM2_OUTBUF    512                  /* room for a literal plus a copy */

/* ------------------------------------------------------------- bit input */
typedef struct {
  const U8 *p;
  U32 len, pos;
  U32 buf;
  int cnt;
} Pm2Bits;

static void pb_fill(Pm2Bits *b, int n)
{
  while (b->cnt < n) {
    b->buf = (b->buf << 8) | (b->pos < b->len ? b->p[b->pos++] : 0u);
    b->cnt += 8;
  }
}

static int pb_peek(Pm2Bits *b, int n)
{
  if (n <= 0) return 0;
  pb_fill(b, n);
  return (int)((b->buf >> (b->cnt - n)) & ((1u << n) - 1u));
}

static int pb_get(Pm2Bits *b, int n)
{
  int v = pb_peek(b, n);
  b->cnt -= n;
  return v;
}

/* ---------------------------------------------------------- Huffman trees */
typedef struct { unsigned offset, bits; } Pm2VarLen;

static const Pm2VarLen pm2_history_tab[] = {
  {   0, 3 }, {   8, 3 }, {  16, 4 }, {  32, 5 },
  {  64, 5 }, {  96, 5 }, { 128, 6 }, { 192, 6 }
};

static const Pm2VarLen pm2_copy_tab[] = {
  {  17, 3 }, {  25, 3 }, {  33, 5 }, {  65, 6 }, { 129, 7 }, { 256, 0 }
};

#define PM2_LEAF   0x80u
#define PM2_CODE_ELEMS  65
#define PM2_OFF_ELEMS   17

typedef struct {
  U8 *tree;
  unsigned treeLen;
  unsigned allocated, next;
} Pm2Build;

static void pm2_tree_init(U8 *tree, unsigned n)
{
  unsigned i;
  for (i = 0; i < n; i++) tree[i] = (U8)PM2_LEAF;
}

static void pm2_tree_single(U8 *tree, unsigned code)
{
  tree[0] = (U8)(code | PM2_LEAF);
}

/* one more level for every slot still waiting in the queue */
static void pm2_expand(Pm2Build *b)
{
  unsigned end, fresh = (b->allocated - b->next) * 2;
  if (b->allocated + fresh > b->treeLen) return;
  end = b->allocated;
  while (b->next < end) {
    b->tree[b->next] = (U8)b->allocated;
    b->allocated += 2;
    b->next++;
  }
}

static int pm2_add_len(Pm2Build *b, const U8 *lens, unsigned num, unsigned want)
{
  unsigned i;
  int more = 0;
  for (i = 0; i < num; i++) {
    if (lens[i] == want) {
      unsigned node = (b->next < b->allocated) ? b->next : 0;
      if (b->next < b->allocated) b->next++;
      b->tree[node] = (U8)(i | PM2_LEAF);
    } else if (lens[i] > want) {
      more = 1;
    }
  }
  return more;
}

static void pm2_build(U8 *tree, unsigned treeLen, const U8 *lens, unsigned num)
{
  Pm2Build b;
  unsigned len = 0;
  b.tree = tree;
  b.treeLen = treeLen;
  b.allocated = 1;
  b.next = 0;
  do {
    pm2_expand(&b);
    len++;
  } while (pm2_add_len(&b, lens, num, len));
}

static int pm2_tree_read(Pm2Bits *bits, const U8 *tree)
{
  U8 code = tree[0];
  while (!(code & PM2_LEAF)) {
    int bit = pb_get(bits, 1);
    code = tree[code + (unsigned)bit];
  }
  return (int)(code & ~PM2_LEAF);
}

/* ------------------------------------------------------- history chain */
typedef struct { U8 prev, next; } Pm2Node;

typedef struct {
  Pm2Node h[256];
  U8 head;
} Pm2Hist;

static void pm2_hist_init(Pm2Hist *l)
{
  unsigned i;
  for (i = 0; i < 256; i++) {
    l->h[i].prev = (U8)(i + 1);
    l->h[i].next = (U8)(i - 1);
  }
  l->head = 0x20;

  l->h[0x7f].prev = 0x00; l->h[0x00].next = 0x7f;
  l->h[0x1f].prev = 0xa0; l->h[0xa0].next = 0x1f;
  l->h[0xdf].prev = 0x80; l->h[0x80].next = 0xdf;
  l->h[0x9f].prev = 0xe0; l->h[0xe0].next = 0x9f;
  l->h[0xff].prev = 0x20; l->h[0x20].next = 0xff;
}

static U8 pm2_hist_find(const Pm2Hist *l, U8 count)
{
  unsigned i;
  U8 code = l->head;
  if (count < 128) {
    for (i = 0; i < count; i++) code = l->h[code].prev;
  } else {
    for (i = 0; i < 256u - count; i++) code = l->h[code].next;
  }
  return code;
}

static void pm2_hist_touch(Pm2Hist *l, U8 b)
{
  Pm2Node *node;
  U8 old_head, old_next;

  if (l->head == b) return;

  node = &l->h[b];
  l->h[node->next].prev = node->prev;
  l->h[node->prev].next = node->next;

  old_head = l->head;
  old_next = l->h[old_head].next;
  node->prev = old_head;
  node->next = old_next;
  l->h[old_next].prev = b;
  l->h[old_head].next = b;
  l->head = b;
}

/* --------------------------------------------------------------- decoder */
typedef struct {
  Pm2Bits bits;
  U8 ring[PM2_RING];
  U32 ringPos;
  Pm2Hist hist;
  int state;                       /* 0 unbuilt, 1..3, 4 continuing */
  U32 rebuildLeft;
  U8 codeTree[PM2_CODE_ELEMS];
  U8 offTree[PM2_OFF_ELEMS];
  int needOffTree;
  U8 out[PM2_OUTBUF];
  U32 outLen;
  XSink *sink;
  int sinkErr;
  int done;
} Pm2Dec;

static int pm2_var(Pm2Bits *bits, const Pm2VarLen *tab, unsigned idx)
{
  if (idx >= 8) return -1;
  return (int)tab[idx].offset + pb_get(bits, (int)tab[idx].bits);
}

static void pm2_flush(Pm2Dec *d)
{
  if (d->outLen && d->sink && d->sink->write && !d->sink->write(d->sink->h, d->out, d->outLen))
    d->sinkErr = 1;
  d->outLen = 0;
}

static int pm2_read_code_tree(Pm2Dec *d)
{
  U8 lens[31];
  int num = pb_get(&d->bits, 5);
  int minLen = pb_get(&d->bits, 3);
  unsigned i;
  int lengthBits;

  d->needOffTree = num >= 10 && !(num == 29 && minLen == 0);
  if (minLen == 0) {
    pm2_tree_single(d->codeTree, (unsigned)(num - 1));
    return 1;
  }
  lengthBits = pb_get(&d->bits, 3);
  if (num < 1 || num > 31 || lengthBits < 1 || lengthBits > 8) return 0;
  for (i = 0; i < (unsigned)num; i++) {
    int v = pb_get(&d->bits, lengthBits);
    lens[i] = v == 0 ? 0 : (U8)(minLen + v - 1);
  }
  pm2_build(d->codeTree, PM2_CODE_ELEMS, lens, (unsigned)num);
  return 1;
}

static int pm2_read_off_tree(Pm2Dec *d, unsigned numOff)
{
  U8 lens[8];
  unsigned off, numCodes = 0, single = 0;

  if (!d->needOffTree) return 1;
  if (numOff > 8) numOff = 8;
  for (off = 0; off < numOff; off++) {
    int len = pb_get(&d->bits, 3);
    lens[off] = (U8)len;
    if (len) { single = off; numCodes++; }
  }
  if (numCodes == 1) { pm2_tree_single(d->offTree, single); return 1; }
  pm2_build(d->offTree, PM2_OFF_ELEMS, lens, numOff);
  return 1;
}

static void pm2_rebuild(Pm2Dec *d)
{
  switch (d->state) {
  case 0:
    pm2_read_code_tree(d);
    pm2_read_off_tree(d, 5);
    d->state = 1;
    d->rebuildLeft = 1024;
    break;
  case 1:
    pm2_read_off_tree(d, 6);
    d->state = 2;
    d->rebuildLeft = 1024;
    break;
  case 2:
    pm2_read_off_tree(d, 7);
    d->state = 3;
    d->rebuildLeft = 2048;
    break;
  case 3:
    if (pb_get(&d->bits, 1) == 1) pm2_read_code_tree(d);
    pm2_read_off_tree(d, 8);
    d->state = 4;
    d->rebuildLeft = 4096;
    break;
  default:
    if (pb_get(&d->bits, 1) == 1) {
      pm2_read_code_tree(d);
      pm2_read_off_tree(d, 8);
    }
    d->rebuildLeft = 4096;
    break;
  }
}

static void pm2_put(Pm2Dec *d, U8 b)
{
  d->ring[d->ringPos] = b;
  d->ringPos = (d->ringPos + 1) & (PM2_RING - 1);
  d->out[d->outLen++] = b;
  pm2_hist_touch(&d->hist, b);
  if (d->outLen >= PM2_OUT) pm2_flush(d);
  if (d->rebuildLeft && --d->rebuildLeft == 0) pm2_rebuild(d);
}

/* 0 ok, 2 corrupt, 3 sink refused */
int xf_pm2_decode(const U8 *in, U32 inLen, XSink *sink, U64 usize)
{
  Pm2Dec *d;
  U64 produced = 0;
  U64 guard = 0;
  int rc = 0;

  d = (Pm2Dec *)zx_zalloc(sizeof(Pm2Dec));
  if (!d) return 2;
  d->sink = sink;
  d->bits.p = in;
  d->bits.len = inLen;
  zx_memset(d->ring, ' ', PM2_RING);
  pm2_hist_init(&d->hist);
  pm2_tree_init(d->codeTree, PM2_CODE_ELEMS);
  pm2_tree_init(d->offTree, PM2_OFF_ELEMS);

  pb_get(&d->bits, 1);                       /* leading bit is unused */
  pm2_rebuild(d);

  while (produced < usize && !d->sinkErr) {
    int code = pm2_tree_read(&d->bits, d->codeTree);
    if (code < 0) break;

    if (code < 8) {
      int off = pm2_var(&d->bits, pm2_history_tab, (unsigned)code);
      if (off < 0) break;
      pm2_put(d, pm2_hist_find(&d->hist, (U8)off));
      produced++;
    } else {
      unsigned c = (unsigned)(code - 8);
      int count, off, i;
      U32 start;

      if (c < 15) count = (int)c + 2;
      else {
        count = pm2_var(&d->bits, pm2_copy_tab, c - 15);
        if (count < 0) break;
      }

      if (c == 0) {
        off = pb_get(&d->bits, 6);
      } else if (c < 20) {
        int v = pm2_tree_read(&d->bits, d->offTree);
        unsigned bits;
        if (v < 0) break;
        if (v == 0) { bits = 6; off = 0; }
        else { bits = (unsigned)v + 5; off = 1 << bits; }
        off += pb_get(&d->bits, (int)bits);
      } else {
        off = 0;
      }

      if (count < 0 || count > PM2_OUT) break;
      if (produced + (U64)count > usize) count = (int)(usize - produced);
      start = d->ringPos + PM2_RING - 1 - (U32)off;
      for (i = 0; i < count; i++) {
        U8 v = d->ring[(start + (U32)i) & (PM2_RING - 1)];
        pm2_put(d, v);
        if (d->sinkErr) break;
      }
      produced += (U64)count;
    }
    if (++guard > usize * 2u + 4096u) break;
  }

  if (!d->sinkErr) pm2_flush(d);
  if (d->sinkErr) rc = 3;
  zx_free(d);
  return rc;
}
