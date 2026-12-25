/* fmt_zcmp.c -- read-only .Z (Unix compress) reader
 *
 * A .Z file is
 *
 *   1F 9D | flags | LZW data
 *
 * with maxbits = flags & 0x1F (9..16) and block mode when flags & 0x80 is
 * set.  Codes are packed MSB first, nine bits wide to begin with, growing by
 * one bit every time the dictionary fills up.  In block mode code 256 is the
 * clear code and the first free code is 257, so a width change can never be
 * mistaken for a clear; without block mode 256 is an ordinary entry.
 *
 * Bit 6 of the flags byte marks an old "block compress" encoder; every
 * decoder ignores it, and so do we.
 */
#include "../xfmt.h"

#define ZC_MAXBITS 16
#define ZC_MAXCODE (1u << ZC_MAXBITS)

typedef struct {
  const U8 *in;
  U64 inLen;
  U64 bitpos;
} ZcIn;

static int zc_bits(ZcIn *z, unsigned n, unsigned *val)
{
  U64 v = 0;
  unsigned i;
  for (i = 0; i < n; i++) {
    U64 byte = z->bitpos >> 3;
    unsigned bit = (unsigned)(z->bitpos & 7u);
    if (byte >= z->inLen) return 0;
    v |= ((z->in[byte] >> bit) & 1u) << i;
    z->bitpos++;
  }
  *val = (unsigned)v;
  return 1;
}

int xf_zcmp_extract(XArc *a, XSink *sink, unsigned idx)
{
  ZxFile *f = xf_file(a);
  ZcIn z;
  U8 hdr[3];
  unsigned maxbits, blockMode;
  U8 *in = NULL;
  U16 *prefix = NULL;
  U8 *suffix = NULL;
  U8 *stack = NULL;
  unsigned next, width, prev = 0;
  long first = -1;
  unsigned flen = 0;
  int rc = 0;
  U8 chunk[16384];
  unsigned chunkLen = 0;

  (void)idx;
  if (!zx_seek(f, 0) || zx_read(f, hdr, 3) != 3) return 2;
  if (hdr[0] != 0x1F || hdr[1] != 0x9D) return 2;
  maxbits = hdr[2] & 0x1Fu;
  blockMode = (hdr[2] & 0x80u) ? 1u : 0u;
  if (maxbits < 9 || maxbits > ZC_MAXBITS) {
    xf_set_error(a, "bad .Z header");
    return 2;
  }

  z.inLen = xf_arc_size(a) > 3 ? xf_arc_size(a) - 3 : 0;
  z.bitpos = 0;
  in = (U8 *)zx_alloc((U32)(z.inLen ? z.inLen : 1));
  if (!in) return 3;
  z.in = in;
  if (z.inLen && zx_read(f, in, (U32)z.inLen) != (U32)z.inLen) { rc = 2; goto done; }

  prefix = (U16 *)zx_alloc(sizeof(U16) * ZC_MAXCODE);
  suffix = (U8 *)zx_alloc(ZC_MAXCODE);
  stack = (U8 *)zx_alloc(ZC_MAXCODE + 2);
  if (!prefix || !suffix || !stack) { rc = 3; goto done; }

  width = 9;
  next = blockMode ? 257 : 256;

  for (;;) {
    unsigned code, c;

    if (!zc_bits(&z, width, &code)) break;

    if (blockMode && code == 256) {     /* clear: back to the initial table */
      width = 9;
      next = 257;
      prev = 0;
      flen = 0;
      continue;
    }

    if (first < 0) {                    /* the very first code is a literal */
      if (code > 255) { rc = 2; goto done; }
      chunk[chunkLen++] = (U8)code;
      first = (long)code;
      prev = code;
      if (chunkLen == sizeof chunk) {
        if (sink && sink->write && !sink->write(sink->h, chunk, chunkLen)) { rc = 3; goto done; }
        chunkLen = 0;
      }
      continue;
    }

    c = code;
    if (code >= next) {                 /* KwKwK: this entry is being built */
      if (code != next) { rc = 2; goto done; }
      stack[flen++] = (U8)first;
      code = prev;
    }
    while (code >= 256) {
      if (flen >= ZC_MAXCODE) { rc = 2; goto done; }
      stack[flen++] = suffix[code];
      code = prefix[code];
    }
    first = (long)code;
    stack[flen++] = (U8)code;

    /* the run comes back out of the stack in reverse */
    while (flen) {
      chunk[chunkLen++] = stack[--flen];
      if (chunkLen == sizeof chunk) {
        if (sink && sink->write && !sink->write(sink->h, chunk, chunkLen)) { rc = 3; goto done; }
        chunkLen = 0;
      }
    }

    if (next < ZC_MAXCODE) {
      prefix[next] = (U16)prev;
      suffix[next] = (U8)first;
      next++;
      if (next > ((1u << width) - 1u) && width < maxbits) width++;
    }
    prev = c;
  }

done:
  if (rc == 0 && chunkLen && sink && sink->write)
    if (!sink->write(sink->h, chunk, chunkLen)) rc = 3;
  zx_free(in);
  zx_free(prefix);
  zx_free(suffix);
  zx_free(stack);
  return rc;
}
