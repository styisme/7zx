/* fmt_rar5.c -- RAR 5.x archives, container plus the "store" method
 *
 * RAR 5 replaced the old byte tags with length prefixed varints and a CRC over
 * every block, and dropped the 255 byte name field for a proper UTF-8 length.
 * Parsing the container is enough to list any RAR 5 archive and to extract the
 * members that were stored without compression (`-m0`, and everything RAR
 * writes for already-compressed payloads).
 *
 * The compressed methods (m1..m5) use RAR 5's own Huffman/LZ engine, which is a
 * different beast than the 3.x one this project already decodes; those members
 * are reported by name instead of being turned into garbage.  Archive
 * encryption (header type 4) is detected and also reported.
 *
 * Formats: header block = [crc32 u32][header size varint][type varint]
 * [flags varint][extra size?][data size?][body], where the CRC covers the size
 * varint and everything after it.
 */
#include "../xfmt.h"

typedef struct {
  U64 data;        /* offset of the packed bytes */
  U64 packSize;
  U64 unpSize;
  U32 crc;
  U32 attrib;
  U32 mtime;
  U32 method;
  U32 hostOs;
  U32 flags;       /* file flags */
} Rar5Ent;

typedef struct Rar5Aux_s {
  Rar5Ent *e;
  unsigned n;
  unsigned cap;
} Rar5Aux;

/* ------------------------------------------------------------- varint input */
typedef struct {
  ZxFile *f;
  U64 pos, end;
} Rar5Rd;

static int r5_byte(Rar5Rd *r, U8 *out)
{
  if (r->pos >= r->end) return 0;
  if (!zx_seek(r->f, r->pos) || zx_read(r->f, out, 1) != 1) return 0;
  r->pos++;
  return 1;
}

static int r5_var(Rar5Rd *r, U64 *out)
{
  U64 v = 0;
  int shift = 0;
  for (;;) {
    U8 b;
    if (shift > 63) return 0;
    if (!r5_byte(r, &b)) return 0;
    v |= (U64)(b & 0x7F) << shift;
    if (!(b & 0x80)) break;
    shift += 7;
  }
  *out = v;
  return 1;
}

static int r5_u32(Rar5Rd *r, U32 *out)
{
  U8 b[4];
  unsigned i;
  for (i = 0; i < 4; i++) if (!r5_byte(r, &b[i])) return 0;
  *out = (U32)b[0] | ((U32)b[1] << 8) | ((U32)b[2] << 16) | ((U32)b[3] << 24);
  return 1;
}

static int r5_read_name(Rar5Rd *r, U64 len, char *dst, U32 cap)
{
  U64 i;
  if (len == 0 || len >= cap) return 0;
  for (i = 0; i < len; i++) {
    U8 b;
    if (!r5_byte(r, &b)) return 0;
    dst[i] = (char)b;
  }
  dst[len] = 0;
  return 1;
}

static U64 r5_unix_to_ft(U32 t)
{
  return ((U64)t + 11644473600ull) * 10000000ull;
}

/* --------------------------------------------------------------- container */
int xf_rar5_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U8 marker[8];
  Rar5Aux *z;
  Rar5Rd r;

  if (!zx_seek(f, 0) || zx_read(f, marker, 8) != 8) {
    xf_set_error(a, "not a RAR archive");
    return 1;
  }
  if (!(marker[0] == 'R' && marker[1] == 'a' && marker[2] == 'r' && marker[3] == '!' &&
        marker[4] == 0x1A && marker[5] == 0x07 && marker[6] == 0x01 && marker[7] == 0x00)) {
    xf_set_error(a, "not a RAR 5 archive");
    return 1;
  }

  z = (Rar5Aux *)zx_zalloc(sizeof(Rar5Aux));
  if (!z) { xf_set_error(a, "out of memory"); return 1; }

  r.f = f;
  r.pos = 8;
  r.end = size;

  for (;;) {
    U32 crc;
    U64 hsize, type, flags;
    U64 extraSize = 0, dataSize = 0;
    U64 bodyStart, bodyEnd;

    if (r.pos + 4 >= size) break;
    if (!r5_u32(&r, &crc)) break;
    if (!r5_var(&r, &hsize)) break;
    if (hsize < 2 || r.pos + hsize > size) break;
    bodyStart = r.pos;
    bodyEnd = bodyStart + hsize;

    if (!r5_var(&r, &type)) break;
    if (!r5_var(&r, &flags)) break;
    if (flags & 0x01) {                       /* extra area size */
      if (!r5_var(&r, &extraSize)) break;
    }
    if (flags & 0x02) {                       /* data size */
      if (!r5_var(&r, &dataSize)) break;
    }

    if (type == 1) {                          /* main header */
      U64 arcFlags = 0;
      if (!r5_var(&r, &arcFlags)) break;
      if (arcFlags & 0x02) {                  /* volume number present */
        U64 vol;
        if (!r5_var(&r, &vol)) break;
      }
    } else if (type == 2 || type == 3) {       /* file / service */
      Rar5Ent e;
      U64 fflags = 0, nameLen = 0;
      char name[Z7X_PATH_MAX];
      U64 dataOff;
      int isDir;

      zx_memset(&e, 0, sizeof(e));
      if (!r5_var(&r, &fflags)) break;
      if (!r5_var(&r, &e.unpSize)) break;
      {
        U64 attrib;
        if (!r5_var(&r, &attrib)) break;
        e.attrib = (U32)attrib;
      }
      if (fflags & 0x02) {                    /* mtime */
        U32 t;
        if (!r5_u32(&r, &t)) break;
        e.mtime = t;
      }
      if (fflags & 0x04) {                    /* data crc32 */
        if (!r5_u32(&r, &e.crc)) break;
      }
      {
        U64 method;
        if (!r5_var(&r, &method)) break;
        e.method = (U32)((method >> 7) & 0x7);   /* 0 = store */
        if ((method & (1u << 6)) != 0) e.method |= 0x100;  /* solid flag */
      }
      {
        U64 hos;
        if (!r5_var(&r, &hos)) break;
        e.hostOs = (U32)hos;
      }
      if (!r5_var(&r, &nameLen)) break;
      if (!r5_read_name(&r, nameLen, name, sizeof name)) break;

      dataOff = bodyEnd;
      e.data = dataOff;
      e.packSize = dataSize;
      e.flags = (U32)fflags;
      isDir = (fflags & 0x01) != 0;

      if (type == 2) {                        /* service headers are not members */
        if (z->n >= z->cap) {
          unsigned cap = z->cap ? z->cap * 2 : 16;
          Rar5Ent *p = (Rar5Ent *)zx_alloc(sizeof(Rar5Ent) * cap);
          if (!p) { zx_free(z); xf_set_error(a, "out of memory"); return 1; }
          if (z->e) {
            zx_memcpy(p, z->e, sizeof(Rar5Ent) * z->n);
            zx_free(z->e);
          }
          z->e = p;
          z->cap = cap;
        }
        z->e[z->n] = e;
        if (!xf_add_entry(a, name, e.unpSize, e.packSize,
                          e.mtime ? r5_unix_to_ft(e.mtime) : 0, e.crc,
                          isDir ? 0x10u : 0x20u, isDir, (fflags & 0x04) != 0)) {
          zx_free(z);
          xf_set_error(a, "out of memory");
          return 1;
        }
        z->n++;
      }
      if (dataSize) {
        if (dataOff + dataSize > size) break;
        r.pos = dataOff + dataSize;
      }
    } else if (type == 4) {                   /* archive encryption header */
      xf_set_error(a, "encrypted RAR5 archives are not supported");
      zx_free(z);
      return 1;
    } else if (type == 5) {                   /* end of archive */
      break;
    } else {
      if (dataSize) r.pos = bodyEnd + dataSize;
    }

    if (r.pos < bodyEnd) r.pos = bodyEnd;
    if (r.pos > size) break;
  }

  if (!xf_arc_count(a)) {
    zx_free(z);
    xf_set_error(a, "not a RAR archive");
    return 1;
  }
  xf_set_aux(a, z);
  return 0;
}

/* ---------------------------------------------------------------- extraction */
int xf_rar5_extract_all(XArc *a, XSink *sink, char **masks, unsigned n_masks)
{
  Rar5Aux *z = (Rar5Aux *)xf_aux(a);
  unsigned i;
  int rc = 0;

  if (!z) return 2;

  for (i = 0; i < z->n && !rc; i++) {
    const XEntry *e = xf_entry(a, i);
    Rar5Ent *fe = &z->e[i];
    int isDir;

    if (!e) break;
    isDir = e->is_dir || (fe->flags & 0x01) != 0;

    if (isDir) {
      if (xf_mask_hit(e->name, masks, n_masks) && sink && sink->open) {
        sink->open(sink->h, i, e->name, 0, e->mtime);
        if (sink->close) sink->close(sink->h, 1);
      }
      continue;
    }
    if (!xf_mask_hit(e->name, masks, n_masks)) continue;

    if ((fe->method & 0x7) != 0) {
      xf_set_error(a, "RAR5 compressed data is not supported yet (stored members are)");
      return 2;
    }
    if (fe->packSize && fe->data + fe->packSize > xf_arc_size(a)) {
      xf_set_error(a, "truncated RAR5 member");
      return 2;
    }

    if (sink->open && !sink->open(sink->h, i, e->name, fe->unpSize, e->mtime))
      continue;

    {
      U64 left = fe->packSize;
      U32 crc = 0;
      int ok = 1;
      if (zx_seek(xf_file(a), fe->data) == 0) ok = 0;
      while (ok && left) {
        U8 buf[1 << 14];
        U32 got = (U32)(left > sizeof(buf) ? sizeof(buf) : left);
        if (zx_read(xf_file(a), buf, got) != got) { ok = 0; break; }
        crc = zx_crc32(crc, buf, got);
        if (sink->write && !sink->write(sink->h, buf, got)) { ok = 0; rc = 3; break; }
        left -= got;
      }
      if (ok && (fe->flags & 0x04) && crc != fe->crc) {
        xf_set_error(a, "RAR5 member CRC mismatch");
        ok = 0;
      }
      if (!ok && !rc) rc = 2;
      if (sink->close) sink->close(sink->h, ok);
    }
  }

  return rc;
}
