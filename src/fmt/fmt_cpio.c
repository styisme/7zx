/* fmt_cpio.c -- read-only cpio reader (newc / crc / odc)
 *
 * Three text based header variants share the same flat layout:
 *
 *   newc, crc:  "070701" | "070702" then 13 eight-digit hex fields
 *               (ino mode uid gid nlink mtime filesize devmajor devminor
 *                rdevmajor rdevminor namesize check), 110 bytes in all
 *   odc:        "070707" then octal fields (dev ino mode uid gid nlink rdev
 *               mtime namesize filesize), 76 bytes in all
 *
 * The name follows the header, then both name and data are padded so the
 * next header starts on a four byte boundary (odc padding is nominal).
 * The archive ends with an entry named "TRAILER!!!".
 */
#include "../xfmt.h"

typedef struct {
  U64 data;
  U64 size;
} CpioEnt;

typedef struct CpioAux_s {
  CpioEnt *e;
  unsigned n, cap;
} CpioAux;

static U64 h_hex(const U8 *p, unsigned n)
{
  U64 v = 0;
  unsigned i;
  for (i = 0; i < n; i++) {
    U8 c = p[i];
    unsigned d;
    if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
    else return v;
    v = (v << 4) | d;
  }
  return v;
}

static U64 h_oct(const U8 *p, unsigned n)
{
  U64 v = 0;
  unsigned i;
  for (i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '7') break;
    v = (v << 3) + (U64)(p[i] - '0');
  }
  return v;
}

static int add_one(CpioAux *z, XArc *a, const char *name, U64 dataoff, U64 size,
                   U32 mode, U64 mtime, int *nfiles)
{
  U32 attr;
  int isdir = ((mode & 0xF000) == 0x4000) ? 1 : 0;

  if (z->n >= z->cap) {
    unsigned cap = z->cap ? z->cap * 2 : 32;
    CpioEnt *p2 = (CpioEnt *)zx_alloc(sizeof(CpioEnt) * cap);
    if (!p2) { xf_set_error(a, "out of memory"); return 1; }
    if (z->e) { zx_memcpy(p2, z->e, sizeof(CpioEnt) * z->n); zx_free(z->e); }
    z->e = p2;
    z->cap = cap;
  }
  z->e[z->n].data = dataoff;
  z->e[z->n].size = size;

  /* the entry table takes DOS attributes; map the permission bits across so
   * the attributes column is not blank */
  attr = 0x20;
  if (mode & 0x100) attr |= 0x01;              /* owner execute */
  if (isdir) attr |= 0x10;
  if (!xf_add_entry(a, name, isdir ? 0 : size, isdir ? 0 : size,
                    mtime * 10000000ull + 116444736000000000ull, 0, attr,
                    isdir, 0)) {
    xf_set_error(a, "out of memory");
    return 1;
  }
  z->n++;
  (*nfiles)++;
  return 0;
}

int xf_cpio_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U64 pos = 0;
  int nfiles = 0;
  CpioAux *z;

  z = (CpioAux *)zx_zalloc(sizeof(CpioAux));
  if (!z) { xf_set_error(a, "out of memory"); return 1; }

  for (;;) {
    U8 h[110];
    char name[Z7X_PATH_MAX];
    U64 namesize = 0, filesize = 0, mode = 0, mtime = 0, dataoff;
    int newc = 0;
    unsigned hlen;

    if (pos + 6 > size) break;
    if (!zx_seek(f, pos) || zx_read(f, h, 6) != 6) break;
    if (h[0] != '0' || h[1] != '7' || h[2] != '0') break;

    if (!(h[3] == '7' && h[4] == '0')) break;
    if (h[5] == '1' || h[5] == '2') newc = 1;      /* newc, crc */
    else if (h[5] == '7') newc = 0;                /* odc */
    else break;

    if (newc) {
      U8 b[110];
      hlen = 110;
      if (pos + hlen > size) break;
      if (!zx_seek(f, pos) || zx_read(f, b, hlen) != (int)hlen) break;
      mode = h_hex(b + 14, 8);
      mtime = h_hex(b + 46, 8);
      filesize = h_hex(b + 54, 8);
      namesize = h_hex(b + 94, 8);
    } else {
      U8 b[76];
      hlen = 76;
      if (pos + hlen > size) break;
      if (!zx_seek(f, pos) || zx_read(f, b, hlen) != (int)hlen) break;
      mode = h_oct(b + 18, 6);
      mtime = h_oct(b + 48, 11);
      namesize = h_oct(b + 59, 6);
      filesize = h_oct(b + 65, 11);
    }

    if (!namesize || namesize >= sizeof name) break;
    if (!zx_seek(f, pos + hlen) || zx_read(f, (U8 *)name, (U32)namesize) != (int)namesize)
      break;
    name[namesize - 1] = 0;                      /* namesize counts the NUL */
    if (name[0] == '.' && name[1] == '/') zx_memmove(name, name + 2, (U32)(namesize - 2));
    if (!name[0]) break;
    {
      static const char tr[] = "TRAILER!!!";
      unsigned k = 0;
      while (k < sizeof tr && name[k] == tr[k]) k++;
      if (k == sizeof tr) break;
    }

    /* newc pads the name and the data to four bytes, odc has no padding */
    dataoff = pos + hlen + namesize;
    if (newc) dataoff = (dataoff + 3u) & ~(U64)3u;
    if (dataoff + filesize > size) {
      /* truncated last member: keep what is there */
      if (dataoff >= size) break;
      filesize = size - dataoff;
    }

    if (add_one(z, a, name, dataoff, filesize, (U32)mode, mtime, &nfiles) != 0) {
      zx_free(z->e);
      zx_free(z);
      return 1;
    }

    pos = dataoff + filesize;
    if (newc) pos = (pos + 3u) & ~(U64)3u;
  }

  if (!nfiles) { zx_free(z->e); zx_free(z); xf_set_error(a, "no files in this cpio archive"); return 1; }
  xf_set_aux(a, z);
  return 0;
}

int xf_cpio_extract(XArc *a, XSink *sink, unsigned idx)
{
  CpioAux *z = (CpioAux *)xf_aux(a);
  const XEntry *e = xf_entry(a, idx);

  if (!z || idx >= z->n || !e) return 2;
  if (!z->e[idx].size) return 0;
  if (!xf_stream_copy(a, z->e[idx].data, z->e[idx].size, sink)) return 2;
  return 0;
}
