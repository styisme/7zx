/* fmt_zip.c -- read-only ZIP reader (stored + deflate, zip64 central directory)
 *
 * No encryption, no zip64 *data descriptors* beyond what the central
 * directory states: the reader trusts the central directory, which is what
 * every normal zip writer produces.
 */
#include "../xfmt.h"

typedef struct {
  U64 data;      /* offset of the entry payload */
  U64 csize;
  U64 usize;
  U32 method;
  U32 crc;
  U32 flags;
} ZipEnt;

typedef struct {
  ZipEnt *e;
  unsigned n, cap;
} ZipAux;

static U32 rd16(const U8 *p) { return (U32)p[0] | ((U32)p[1] << 8); }
static U32 rd32(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}
static U64 rd64(const U8 *p) { return (U64)rd32(p) | ((U64)rd32(p + 4) << 32); }

static int aux_push(ZipAux *z, const ZipEnt *e)
{
  if (z->n == z->cap) {
    unsigned cap = z->cap ? z->cap * 2 : 64;
    ZipEnt *ne = (ZipEnt *)zx_alloc(sizeof(ZipEnt) * cap);
    if (!ne) return 0;
    if (z->e) { zx_memcpy(ne, z->e, sizeof(ZipEnt) * z->n); zx_free(z->e); }
    z->e = ne;
    z->cap = cap;
  }
  z->e[z->n++] = *e;
  return 1;
}

int xf_zip_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U64 tail;
  U8 *buf;
  U32 got;
  long eocd = -1;
  U64 cdOff = 0, cdSize = 0, nEnt = 0;
  ZipAux *z;

  if (size < 22) { xf_set_error(a, "file is too small to be a zip"); return 1; }
  tail = size > 65557 ? 65557 : size;
  buf = (U8 *)zx_alloc((size_t)tail);
  if (!buf) { xf_set_error(a, "out of memory"); return 1; }
  if (!zx_seek(f, size - tail) || zx_read(f, buf, (U32)tail) != tail) {
    zx_free(buf);
    xf_set_error(a, "cannot read the zip trailer");
    return 1;
  }
  {
    long i;
    for (i = (long)tail - 22; i >= 0; i--) {
      if (buf[i] == 'P' && buf[i + 1] == 'K' && buf[i + 2] == 5 && buf[i + 3] == 6) {
        eocd = i;
        break;
      }
    }
  }
  if (eocd < 0) { zx_free(buf); xf_set_error(a, "no end-of-central-directory record"); return 1; }
  nEnt = rd16(buf + eocd + 10);
  cdSize = rd32(buf + eocd + 12);
  cdOff = rd32(buf + eocd + 16);

  /* zip64 locator right before the EOCD */
  if (eocd >= 20 && buf[eocd - 20] == 'P' && buf[eocd - 19] == 'K' &&
      buf[eocd - 18] == 6 && buf[eocd - 17] == 7) {
    U64 z64 = rd64(buf + eocd - 20 + 8);
    U8 rec[56];
    if (zx_seek(f, z64) && zx_read(f, rec, 56) == 56 &&
        rec[0] == 'P' && rec[1] == 'K' && rec[2] == 6 && rec[3] == 6) {
      nEnt = rd64(rec + 32);
      cdSize = rd64(rec + 40);
      cdOff = rd64(rec + 48);
    }
  }
  zx_free(buf);

  if (cdOff + cdSize > size || cdSize == 0 || nEnt == 0) {
    xf_set_error(a, "the central directory is out of range");
    return 1;
  }
  buf = (U8 *)zx_alloc((size_t)(cdSize > (1u << 26) ? (1u << 26) : cdSize));
  if (!buf) { xf_set_error(a, "out of memory"); return 1; }
  z = (ZipAux *)zx_zalloc(sizeof(ZipAux));
  if (!z) { zx_free(buf); xf_set_error(a, "out of memory"); return 1; }
  xf_set_aux(a, z);

  {
    U64 pos = cdOff, end = cdOff + cdSize;
    U32 cap = (U32)(cdSize > (1u << 26) ? (1u << 26) : cdSize);
    while (pos + 46 <= end) {
      U8 hdr[46];
      U32 nlen, elen, clen;
      U64 usize, csize, lho;
      ZipEnt e;
      char name[Z7X_PATH_MAX];

      if (!zx_seek(f, pos) || zx_read(f, hdr, 46) != 46) break;
      if (!(hdr[0] == 'P' && hdr[1] == 'K' && hdr[2] == 1 && hdr[3] == 2)) break;
      nlen = rd16(hdr + 28);
      elen = rd16(hdr + 30);
      clen = rd16(hdr + 32);
      if (nlen == 0 || nlen >= sizeof(name) || pos + 46 + nlen + elen + clen > end) break;
      if (zx_read(f, buf, nlen) != nlen) break;
      zx_memcpy(name, buf, nlen);
      name[nlen] = 0;
      if (elen) {
        U8 *ex = (U8 *)zx_alloc(elen);
        if (ex && zx_read(f, ex, elen) == elen) {
          U32 o = 0;
          while (o + 4 <= elen) {
            U32 id = rd16(ex + o), sz = rd16(ex + o + 2);
            if (id == 0x0001) {
              U32 k = o + 4;
              /* the order follows which fields are saturated */
              if (rd32(hdr + 24) == 0xFFFFFFFFu && k + 8 <= o + 4 + sz) { usize = rd64(ex + k); k += 8; }
              if (rd32(hdr + 20) == 0xFFFFFFFFu && k + 8 <= o + 4 + sz) { csize = rd64(ex + k); k += 8; }
              if (rd32(hdr + 42) == 0xFFFFFFFFu && k + 8 <= o + 4 + sz) { lho = rd64(ex + k); k += 8; }
            }
            o += 4 + sz;
          }
          zx_free(ex);
        } else if (ex) zx_free(ex);
      }
      usize = (rd32(hdr + 24) == 0xFFFFFFFFu) ? usize : rd32(hdr + 24);
      csize = (rd32(hdr + 20) == 0xFFFFFFFFu) ? csize : rd32(hdr + 20);
      lho = (rd32(hdr + 42) == 0xFFFFFFFFu) ? lho : rd32(hdr + 42);
      (void)cap;

      /* payload offset comes from the local header: only its name/extra
       * lengths matter, the sizes may be zeroed by data descriptors */
      {
        U8 lh[30];
        U64 data = 0;
        if (lho + 30 <= size && zx_seek(f, lho) && zx_read(f, lh, 30) == 30 &&
            lh[0] == 'P' && lh[1] == 'K' && lh[2] == 3 && lh[3] == 4)
          data = lho + 30 + rd16(lh + 26) + rd16(lh + 28);
        else
          data = lho + 30;                    /* best effort */
        zx_memset(&e, 0, sizeof(e));
        e.data = data;
        e.csize = csize;
        e.usize = usize;
        e.method = rd16(hdr + 10);
        e.crc = rd32(hdr + 16);
        e.flags = rd16(hdr + 8);
        if (!aux_push(z, &e)) break;
      }
      {
        U32 attr = rd32(hdr + 38);
        int is_dir = (name[nlen - 1] == '/' || name[nlen - 1] == '\\');
        char clean[Z7X_PATH_MAX];
        unsigned i, k = 0;
        for (i = 0; name[i] && k + 1 < sizeof(clean); i++) {
          char c = name[i];
          clean[k++] = (c == '/') ? '\\' : c;
        }
        while (k && clean[k - 1] == '\\') k--;
        clean[k] = 0;
        if (k == 0) { pos += 46 + nlen + elen + clen; continue; }
        xf_add_entry(a, clean, usize, csize,
                     xf_dos_time(rd16(hdr + 14), rd16(hdr + 12)), e.crc,
                     is_dir ? 0x10 : ((attr >> 16) ? (attr >> 16) : 0x20),
                     is_dir, 1);
      }
      pos += 46 + nlen + elen + clen;
    }
  }
  zx_free(buf);
  if (xf_arc_count(a) == 0) { xf_set_error(a, "the zip contains no entries"); return 1; }
  return 0;
}

int xf_zip_extract(XArc *a, XSink *sink, unsigned idx)
{
  ZipAux *z = (ZipAux *)xf_aux(a);
  const XEntry *e = xf_entry(a, idx);
  ZipEnt *ze;

  if (!z || idx >= z->n || !e) return 2;
  ze = &z->e[idx];
  if (e->is_dir) return 0;
  if (ze->flags & 1) { xf_set_error(a, "the entry is encrypted (zipcrypto/AES), which is not supported"); return 2; }
  if (ze->method == 0) {
    if (!xf_stream_copy(a, ze->data, ze->csize, sink)) return 2;
    return 0;
  }
  if (ze->method == 8) {
    U64 produced = 0, used = 0;
    int rc;
    if (!zx_seek(xf_file(a), ze->data)) return 2;
    rc = zx_inflate_raw(xf_file(a), (InfSink)sink->write, sink->h, &produced, &used, NULL, 0);
    if (rc != 0) { xf_set_error(a, "deflate stream is corrupt"); return 2; }
    return 0;
  }
  xf_set_error(a, "unsupported zip compression method");
  return 2;
}
