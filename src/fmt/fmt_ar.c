/* fmt_ar.c -- read-only ar / deb reader
 *
 * An ar archive is the flat sequence
 *
 *   "!<arch>\n" then { 16 name | 12 mtime | 6 uid | 6 gid | 8 mode |
 *                       10 size | "`\n" } data
 *
 * with the data padded to an even offset.  Names end with '/', the special
 * members "//" (GNU long name table) and "/" (symbol table) carry no file.
 * Debian packages are ar archives with three members, so a .deb opens the
 * same way.
 */
#include "../xfmt.h"

typedef struct {
  U64 data;
  U64 size;
} ArEnt;

typedef struct ArAux_s {
  ArEnt  *e;
  unsigned n, cap;
} ArAux;

static U32 a16(const U8 *p) { return (U32)p[0] | ((U32)p[1] << 8); }

static U64 a_dec(const U8 *p, unsigned n)
{
  U64 v = 0;
  unsigned i = 0;
  while (i < n && p[i] == ' ') i++;
  for (; i < n; i++) {
    if (p[i] < '0' || p[i] > '9') break;
    v = v * 10 + (U64)(p[i] - '0');
  }
  return v;
}

int xf_ar_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U64 pos = 8;
  ArAux *z;
  U8 *longnames = NULL;
  U64 longlen = 0;
  int nfiles = 0;

  {
    U8 magic[8];
    if (size < 8 || !zx_seek(f, 0) || zx_read(f, magic, 8) != 8 ||
        magic[0] != '!' || magic[1] != '<' || magic[2] != 'a' ||
        magic[3] != 'r' || magic[4] != 'c' || magic[5] != 'h' ||
        magic[6] != '>' || magic[7] != '\n') {
      xf_set_error(a, "not an ar archive");
      return 1;
    }
  }

  z = (ArAux *)zx_zalloc(sizeof(ArAux));
  if (!z) { xf_set_error(a, "out of memory"); return 1; }

  while (pos + 60 <= size) {
    U8 h[60];
    char name[64];
    unsigned ni = 0;
    U64 mtime, fsize;
    U64 dataoff, datasize;
    char full[Z7X_PATH_MAX];

    if (!zx_seek(f, pos) || zx_read(f, h, 60) != 60) break;
    if (h[58] != '`' || h[59] != '\n') break;

    while (ni < 16 && h[ni] != ' ') {
      name[ni] = (char)h[ni];
      ni++;
    }
    name[ni] = 0;
    mtime = a_dec(h + 16, 12);
    fsize = a_dec(h + 48, 10);

    if (ni == 0) break;

    if (name[1] == 0 && name[0] == '/') {          /* symbol table */
      pos += 60 + fsize + (fsize & 1);
      continue;
    }
    if (name[0] == '/' && name[1] == '/') {        /* GNU long name table */
      if (fsize && fsize < (16u << 20)) {
        zx_free(longnames);
        longnames = (U8 *)zx_alloc((U32)fsize);
        if (longnames && zx_read(f, longnames, (U32)fsize) == (U32)fsize) longlen = fsize;
        else { longlen = 0; }
      }
      pos += 60 + fsize + (fsize & 1);
      continue;
    }

    full[0] = 0;
    dataoff = pos + 60;
    datasize = fsize;
    if (name[0] == '/' && name[1] >= '0' && name[1] <= '9' && longnames) {
      /* "/123" refers to the long name table */
      U64 off = a_dec((const U8 *)name + 1, ni - 1);
      U64 k = 0;
      while (off + k < longlen && k + 1 < sizeof full && longnames[off + k] != '\n') {
        full[k] = (char)longnames[off + k];
        k++;
      }
      full[k] = 0;
      if (k && full[k - 1] == '/') full[k - 1] = 0;   /* names end with "/" */
    } else if (name[0] == '#' && name[1] == '1' && name[2] == '/') {
      /* BSD style: the name is stored in front of the data */
      U64 nlen = a_dec((const U8 *)name + 3, ni - 3);
      if (nlen && nlen < sizeof full && fsize >= nlen) {
        U8 tmp[Z7X_PATH_MAX];
        if (!zx_seek(f, pos + 60) || zx_read(f, tmp, (U32)nlen) != (U32)nlen) break;
        zx_memcpy(full, tmp, (U32)nlen);
        full[nlen] = 0;
        dataoff = pos + 60 + nlen;
        datasize = fsize - nlen;
      }
    } else {
      unsigned k = 0;
      while (k + 1 < sizeof full && name[k] && name[k] != '/') {
        full[k] = name[k];
        k++;
      }
      full[k] = 0;
    }

    if (!full[0]) {
      pos += 60 + fsize + (fsize & 1);
      continue;
    }

    if (z->n >= z->cap) {
      unsigned cap = z->cap ? z->cap * 2 : 32;
      ArEnt *p2 = (ArEnt *)zx_alloc(sizeof(ArEnt) * cap);
      if (!p2) { xf_set_error(a, "out of memory"); return 1; }
      if (z->e) { zx_memcpy(p2, z->e, sizeof(ArEnt) * z->n); zx_free(z->e); }
      z->e = p2;
      z->cap = cap;
    }
    z->e[z->n].data = dataoff;
    z->e[z->n].size = datasize;
    {
      U32 attr = (U32)a_dec(h + 40, 8);
      U64 mt = mtime * 10000000ull + 116444736000000000ull;
      if (!xf_add_entry(a, full, datasize, datasize, mt, 0, attr ? attr : 0x20, 0, 0)) {
        xf_set_error(a, "out of memory");
        return 1;
      }
      z->n++;
      nfiles++;
    }
    pos += 60 + fsize + (fsize & 1);
  }

  zx_free(longnames);
  if (!nfiles) { xf_set_error(a, "no files in this ar archive"); return 1; }
  xf_set_aux(a, z);
  return 0;
}

int xf_ar_extract(XArc *a, XSink *sink, unsigned idx)
{
  ArAux *z = (ArAux *)xf_aux(a);
  const XEntry *e = xf_entry(a, idx);

  if (!z || idx >= z->n || !e) return 2;
  if (!z->e[idx].size) return 0;
  if (!xf_stream_copy(a, z->e[idx].data, z->e[idx].size, sink)) return 2;
  return 0;
}
