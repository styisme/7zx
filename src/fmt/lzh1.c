/* lzh1.c -- the "old family" of LHA compression methods
 *
 * Three decoders live here, all of them used by archives from the DOS and
 * Amiga era:
 *
 *   -lh1-  LZSS with a 4 KB window plus a dynamic (adaptive) Huffman tree
 *   -lh2-  the same, 8 KB window
 *   -lz5-  LArc: eight commands per control byte, 4 KB window
 *   -lzs-  LArc: one bit per command, 2 KB window
 *
 * The two adaptive ones share one implementation; the window size is the only
 * difference.  The tree is rebuilt in place as symbols arrive (the FGK style
 * reordering that the original LHA used), so it has to follow the reference
 * exactly: leaves at the end of the node array, nodes ordered by frequency,
 * one group per distinct frequency, and a full rebuild once the root counter
 * passes 32 K.
 *
 * Everything is decompression only and self contained -- no CRT, no libc.
 */
#include "../xfmt.h"

#define LZH1_NUM_CODES  314            /* 256 bytes + 58 copy codes */
#define LZH1_NUM_NODES  (LZH1_NUM_CODES * 2 - 1)
#define LZH1_NUM_OFFSETS 64
#define LZH1_MIN_OFFLEN 3
#define LZH1_COPY_THRESHOLD 3
#define LZH1_REORDER_LIMIT (32 * 1024)

/* ------------------------------------------------------------- bit input */
typedef struct {
  const U8 *p;
  U32 len, pos;
  U32 buf;
  int cnt;
  int err;
} Lzh1Bits;

static void b1_fill(Lzh1Bits *b, int n)
{
  while (b->cnt < n) {
    if (b->pos < b->len) b->buf = (b->buf << 8) | b->p[b->pos++];
    else { b->buf <<= 8; b->err = 1; }
    b->cnt += 8;
  }
}

static int b1_peek(Lzh1Bits *b, int n)
{
  if (n <= 0) return 0;
  b1_fill(b, n);
  return (int)((b->buf >> (b->cnt - n)) & ((1u << n) - 1u));
}

static int b1_read(Lzh1Bits *b, int n)
{
  int v = b1_peek(b, n);
  b->cnt -= n;
  return v;
}

/* --------------------------------------------------------- adaptive Huffman */
typedef struct {
  U16 leaf;         /* 1 = leaf, and then child_index is the symbol */
  U16 child_index;
  U16 parent;
  U16 freq;
  U16 group;
} Lzh1Node;

typedef struct {
  Lzh1Bits bits;
  U8 *ring;
  U32 ringSize, ringMask, ringPos;
  Lzh1Node *nodes;
  U16 *leafNodes;
  U16 *groups;
  U16 *groupLeader;
  U8 offsetLookup[256];
  U8 offsetLengths[LZH1_NUM_OFFSETS];
  U32 numGroups;
} Lzh1Dec;

static const U8 lzh1_offset_fdist[] = { 1, 3, 8, 12, 24, 16 };

static U16 d1_alloc_group(Lzh1Dec *d)
{
  U16 g = d->groups[d->numGroups];
  d->numGroups++;
  return g;
}

static void d1_free_group(Lzh1Dec *d, U16 g)
{
  d->numGroups--;
  d->groups[d->numGroups] = g;
}

static void d1_init_groups(Lzh1Dec *d)
{
  unsigned i;
  for (i = 0; i < LZH1_NUM_NODES; i++) d->groups[i] = (U16)i;
  d->numGroups = 0;
}

static void d1_init_tree(Lzh1Dec *d)
{
  unsigned i, child;
  int nodeIndex;
  U16 leafGroup;
  Lzh1Node *node;

  nodeIndex = LZH1_NUM_NODES - 1;
  leafGroup = d1_alloc_group(d);

  for (i = 0; i < LZH1_NUM_CODES; i++) {
    node = &d->nodes[nodeIndex];
    node->leaf = 1;
    node->child_index = (U16)i;
    node->freq = 1;
    node->group = leafGroup;
    node->parent = 0;

    d->groupLeader[leafGroup] = (U16)nodeIndex;
    d->leafNodes[i] = (U16)nodeIndex;
    nodeIndex--;
  }

  child = LZH1_NUM_NODES - 1;
  while (nodeIndex >= 0) {
    node = &d->nodes[nodeIndex];
    node->leaf = 0;
    node->child_index = (U16)child;
    node->parent = 0;
    d->nodes[child].parent = (U16)nodeIndex;
    d->nodes[child - 1].parent = (U16)nodeIndex;
    node->freq = (U16)(d->nodes[child].freq + d->nodes[child - 1].freq);
    if (node->freq == d->nodes[nodeIndex + 1].freq)
      node->group = d->nodes[nodeIndex + 1].group;
    else
      node->group = d1_alloc_group(d);
    d->groupLeader[node->group] = (U16)nodeIndex;
    nodeIndex--;
    child -= 2;
  }
}

static void d1_fill_offset_range(Lzh1Dec *d, U8 code, unsigned mask, unsigned offset)
{
  unsigned i;
  for (i = 0; (i & ~mask) == 0; i++) d->offsetLookup[code | i] = (U8)offset;
}

static void d1_init_offset_table(Lzh1Dec *d)
{
  unsigned i, j, len;
  U8 code = 0, iterbit, offset = 0;

  for (i = 0; i < sizeof lzh1_offset_fdist; i++) {
    len = i + LZH1_MIN_OFFLEN;
    iterbit = (U8)(1u << (8 - len));
    for (j = 0; j < lzh1_offset_fdist[i]; j++) {
      d1_fill_offset_range(d, code, (unsigned)(iterbit - 1), offset);
      d->offsetLengths[offset] = (U8)len;
      code = (U8)(code + iterbit);
      offset++;
    }
  }
}

static U16 d1_make_group_leader(Lzh1Dec *d, U16 nodeIndex)
{
  Lzh1Node *node, *leader;
  U16 group, leaderIndex;
  unsigned tmp;

  group = d->nodes[nodeIndex].group;
  leaderIndex = d->groupLeader[group];
  if (leaderIndex == nodeIndex) return nodeIndex;

  node = &d->nodes[nodeIndex];
  leader = &d->nodes[leaderIndex];

  tmp = leader->leaf; leader->leaf = node->leaf; node->leaf = (U16)tmp;
  tmp = leader->child_index; leader->child_index = node->child_index;
  node->child_index = (U16)tmp;

  if (node->leaf) d->leafNodes[node->child_index] = nodeIndex;
  else {
    d->nodes[node->child_index].parent = nodeIndex;
    d->nodes[node->child_index - 1].parent = nodeIndex;
  }
  if (leader->leaf) d->leafNodes[leader->child_index] = leaderIndex;
  else {
    d->nodes[leader->child_index].parent = leaderIndex;
    d->nodes[leader->child_index - 1].parent = leaderIndex;
  }
  return leaderIndex;
}

static void d1_increment_node_freq(Lzh1Dec *d, U16 nodeIndex)
{
  Lzh1Node *node, *other;

  node = &d->nodes[nodeIndex];
  other = &d->nodes[nodeIndex - 1];
  ++node->freq;

  if (nodeIndex < LZH1_NUM_NODES - 1 &&
      node->group == d->nodes[nodeIndex + 1].group) {
    ++d->groupLeader[node->group];
    if (node->freq == other->freq) node->group = other->group;
    else {
      node->group = d1_alloc_group(d);
      d->groupLeader[node->group] = nodeIndex;
    }
  } else if (node->freq == other->freq) {
    d1_free_group(d, node->group);
    node->group = other->group;
  }
}

static void d1_reconstruct_tree(Lzh1Dec *d)
{
  Lzh1Node *leaf;
  unsigned child, freq, group;
  int i;

  leaf = d->nodes;
  for (i = 0; i < LZH1_NUM_NODES; i++) {
    if (d->nodes[i].leaf) {
      leaf->leaf = 1;
      leaf->child_index = d->nodes[i].child_index;
      leaf->freq = (U16)((d->nodes[i].freq + 1) / 2);
      ++leaf;
    }
  }

  leaf = &d->nodes[LZH1_NUM_CODES - 1];
  child = LZH1_NUM_NODES - 1;
  i = LZH1_NUM_NODES - 1;

  while (i >= 0) {
    while ((int)child - i < 2) {
      d->nodes[i] = *leaf;
      d->leafNodes[leaf->child_index] = (U16)i;
      --i; --leaf;
    }
    freq = (unsigned)(d->nodes[child].freq + d->nodes[child - 1].freq);
    while (leaf >= d->nodes && freq >= leaf->freq) {
      d->nodes[i] = *leaf;
      d->leafNodes[leaf->child_index] = (U16)i;
      --i; --leaf;
    }
    d->nodes[i].leaf = 0;
    d->nodes[i].freq = (U16)freq;
    d->nodes[i].child_index = (U16)child;
    d->nodes[child].parent = (U16)i;
    d->nodes[child - 1].parent = (U16)i;
    --i;
    child -= 2;
  }

  d1_init_groups(d);
  group = d1_alloc_group(d);
  d->nodes[0].group = (U16)group;
  d->groupLeader[group] = 0;
  for (i = 1; i < LZH1_NUM_NODES; i++) {
    if (d->nodes[i].freq == d->nodes[i - 1].freq)
      d->nodes[i].group = d->nodes[i - 1].group;
    else {
      group = d1_alloc_group(d);
      d->nodes[i].group = (U16)group;
      d->groupLeader[group] = (U16)i;
    }
  }
}

static void d1_increment_for_code(Lzh1Dec *d, U16 code)
{
  U16 nodeIndex;

  if (d->nodes[0].freq >= LZH1_REORDER_LIMIT) d1_reconstruct_tree(d);
  ++d->nodes[0].freq;

  nodeIndex = d->leafNodes[code];
  while (nodeIndex != 0) {
    nodeIndex = d1_make_group_leader(d, nodeIndex);
    d1_increment_node_freq(d, nodeIndex);
    nodeIndex = d->nodes[nodeIndex].parent;
  }
}

static int d1_read_code(Lzh1Dec *d, U16 *result)
{
  unsigned nodeIndex = 0;
  int bit;

  while (!d->nodes[nodeIndex].leaf) {
    bit = b1_read(&d->bits, 1);
    if (d->bits.err) return 0;
    nodeIndex = d->nodes[nodeIndex].child_index - (unsigned)bit;
  }
  *result = d->nodes[nodeIndex].child_index;
  d1_increment_for_code(d, *result);
  return 1;
}

static int d1_read_offset(Lzh1Dec *d, unsigned *result)
{
  unsigned offset;
  int future, low;

  future = b1_peek(&d->bits, 8);
  if (d->bits.err) return 0;
  offset = d->offsetLookup[future];
  b1_read(&d->bits, d->offsetLengths[offset]);
  low = b1_read(&d->bits, 6);
  if (d->bits.err) return 0;
  *result = (offset << 6) | (unsigned)low;
  return 1;
}

/* ---------------------------------------------------------------- output */
typedef struct {
  XSink *sink;
  U8 *buf;
  U32 len;
  int failed;
} Lzh1Out;

static void o1_flush(Lzh1Out *o)
{
  if (o->len && o->sink && o->sink->write && !o->sink->write(o->sink->h, o->buf, o->len))
    o->failed = 1;
  o->len = 0;
}

static void o1_byte(Lzh1Out *o, U8 v)
{
  o->buf[o->len++] = v;
  if (o->len == 4096) o1_flush(o);
}

/* 0 ok, 2 corrupt, 3 sink refused */
int xf_lzh1_decode(const U8 *in, U32 inLen, U32 dictbits, XSink *sink, U64 usize)
{
  Lzh1Dec *d;
  Lzh1Out o;
  U64 produced = 0;
  int rc = 0;

  if (dictbits < 12) dictbits = 12;
  if (dictbits > 13) dictbits = 13;

  d = (Lzh1Dec *)zx_zalloc(sizeof(Lzh1Dec));
  if (!d) return 2;
  d->nodes = (Lzh1Node *)zx_alloc(sizeof(Lzh1Node) * LZH1_NUM_NODES);
  d->leafNodes = (U16 *)zx_alloc(sizeof(U16) * LZH1_NUM_CODES);
  d->groups = (U16 *)zx_alloc(sizeof(U16) * LZH1_NUM_NODES);
  d->groupLeader = (U16 *)zx_alloc(sizeof(U16) * LZH1_NUM_NODES);
  d->ringSize = 1u << dictbits;
  d->ringMask = d->ringSize - 1;
  d->ring = (U8 *)zx_alloc(d->ringSize);
  o.buf = (U8 *)zx_alloc(4096);
  o.sink = sink;
  o.len = 0;
  o.failed = 0;

  if (!d->nodes || !d->leafNodes || !d->groups || !d->groupLeader || !d->ring || !o.buf) {
    rc = 2;
    goto done;
  }

  d->bits.p = in;
  d->bits.len = inLen;
  d->bits.pos = 0;
  d->bits.buf = 0;
  d->bits.cnt = 0;
  d->bits.err = 0;

  d1_init_groups(d);
  d1_init_tree(d);
  d1_init_offset_table(d);
  zx_memset(d->ring, ' ', d->ringSize);
  d->ringPos = 0;

  while (produced < usize) {
    U16 code;
    if (!d1_read_code(d, &code)) break;

    if (code < 0x100) {
      U8 v = (U8)code;
      d->ring[d->ringPos] = v;
      d->ringPos = (d->ringPos + 1) & d->ringMask;
      o1_byte(&o, v);
      produced++;
    } else {
      unsigned offset, count, i, pos;
      if (!d1_read_offset(d, &offset)) break;
      count = (unsigned)code - 0x100u + LZH1_COPY_THRESHOLD;
      pos = (d->ringPos - offset - 1u) & d->ringMask;
      if (produced + count > usize) count = (unsigned)(usize - produced);
      for (i = 0; i < count; i++) {
        U8 v = d->ring[pos];
        d->ring[d->ringPos] = v;
        d->ringPos = (d->ringPos + 1) & d->ringMask;
        pos = (pos + 1) & d->ringMask;
        o1_byte(&o, v);
      }
      produced += count;
    }
    if (o.failed) { rc = 3; break; }
  }

  if (!o.failed) o1_flush(&o);
  if (o.failed) rc = 3;

done:
  zx_free(d->nodes);
  zx_free(d->leafNodes);
  zx_free(d->groups);
  zx_free(d->groupLeader);
  zx_free(d->ring);
  zx_free(o.buf);
  zx_free(d);
  return rc;
}

/* ------------------------------------------------------- LArc -lz5- and -lzs- */
static void lz5_fill_initial(U8 *ring)
{
  unsigned i, j, k = 0;

  for (i = 0; i < 256; i++)
    for (j = 0; j < 13; j++) ring[k++] = (U8)i;
  for (i = 0; i < 256; i++) ring[k++] = (U8)i;
  for (i = 0; i < 256; i++) ring[k++] = (U8)(255 - i);
  for (i = 0; i < 128; i++) ring[k++] = 0;
  for (i = 0; i < 110; i++) ring[k++] = ' ';
  for (i = 0; i < 18; i++) ring[k++] = 0;
}

/* 0 ok, 2 corrupt, 3 sink refused */
int xf_lz5_decode(const U8 *in, U32 inLen, XSink *sink, U64 usize)
{
  U8 *ring;
  U8 *out;
  U32 outLen = 0;
  U32 pos, ringPos;
  U64 produced = 0;
  int rc = 0;

  ring = (U8 *)zx_alloc(4096);
  out = (U8 *)zx_alloc(4096);
  if (!ring || !out) { zx_free(ring); zx_free(out); return 2; }
  lz5_fill_initial(ring);
  ringPos = 4096 - 18;
  pos = 0;

  while (pos < inLen && produced < usize) {
    U8 bitmap = in[pos++];
    unsigned bit;
    for (bit = 0; bit < 8 && produced < usize; bit++) {
      if (bitmap & (1u << bit)) {
        U8 v;
        if (pos >= inLen) { pos = inLen; break; }
        v = in[pos++];
        ring[ringPos] = v;
        ringPos = (ringPos + 1) & 4095u;
        out[outLen++] = v;
        produced++;
      } else {
        unsigned start, len, i;
        if (pos + 2 > inLen) { pos = inLen; break; }
        start = (((unsigned)in[pos + 1] & 0xf0u) << 4) | in[pos];
        len = ((unsigned)in[pos + 1] & 0x0fu) + 3;
        pos += 2;
        if (produced + len > usize) len = (unsigned)(usize - produced);
        for (i = 0; i < len; i++) {
          U8 v = ring[(start + i) & 4095u];
          ring[ringPos] = v;
          ringPos = (ringPos + 1) & 4095u;
          out[outLen++] = v;
        }
        produced += len;
      }
      if (outLen >= 4096) {
        if (sink && sink->write && !sink->write(sink->h, out, outLen)) { rc = 3; break; }
        outLen = 0;
      }
    }
    if (rc) break;
  }
  if (!rc && outLen && sink && sink->write && !sink->write(sink->h, out, outLen)) rc = 3;

  zx_free(ring);
  zx_free(out);
  return rc;
}

/* 0 ok, 2 corrupt, 3 sink refused */
int xf_lzs_decode(const U8 *in, U32 inLen, XSink *sink, U64 usize)
{
  U8 *ring;
  U8 *out;
  U32 outLen = 0;
  U32 ringPos;
  U64 produced = 0;
  Lzh1Bits b;
  int rc = 0;

  ring = (U8 *)zx_alloc(2048);
  out = (U8 *)zx_alloc(2048 + 32);
  if (!ring || !out) { zx_free(ring); zx_free(out); return 2; }
  zx_memset(ring, ' ', 2048);
  ringPos = 2048 - 17;

  b.p = in;
  b.len = inLen;
  b.pos = 0;
  b.buf = 0;
  b.cnt = 0;
  b.err = 0;

  while (produced < usize) {
    int bit = b1_read(&b, 1);
    if (b.err) break;
    if (bit) {
      int v = b1_read(&b, 8);
      if (b.err) break;
      ring[ringPos] = (U8)v;
      ringPos = (ringPos + 1) & 2047u;
      out[outLen++] = (U8)v;
      produced++;
    } else {
      int p = b1_read(&b, 11);
      int l = b1_read(&b, 4);
      unsigned i, len;
      if (b.err) break;
      len = (unsigned)l + 2;
      if (produced + len > usize) len = (unsigned)(usize - produced);
      for (i = 0; i < len; i++) {
        U8 v = ring[(unsigned)p & 2047u];
        p++;
        ring[ringPos] = v;
        ringPos = (ringPos + 1) & 2047u;
        out[outLen++] = v;
      }
      produced += len;
    }
    if (outLen >= 2048) {
      if (sink && sink->write && !sink->write(sink->h, out, outLen)) { rc = 3; break; }
      outLen = 0;
    }
    if (rc) break;
  }
  if (!rc && outLen && sink && sink->write && !sink->write(sink->h, out, outLen)) rc = 3;

  zx_free(ring);
  zx_free(out);
  return rc;
}
