/* fmt_iso.c -- read-only ISO9660 (Joliet names when present, Rock Ridge skipped)
 *
 * Only the directory tree is walked; multi-extent files are not joined, which
 * matches what 7-Zip does for plain images.
 */
#include "../xfmt.h"

typedef struct {
  U64 lba;
  U64 size;
  int is_dir;
} IsoEnt;

typedef struct { IsoEnt *e; unsigned n, cap; } IsoAux;

static U32 rd32le(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

static int push(IsoAux *s, const IsoEnt *e)
{
  if (s->n == s->cap) {
    unsigned cap = s->cap ? s->cap * 2 : 128;
    IsoEnt *ne = (IsoEnt *)zx_alloc(sizeof(IsoEnt) * cap);
    if (!ne) return 0;
    if (s->e) { zx_memcpy(ne, s->e, sizeof(IsoEnt) * s->n); zx_free(s->e); }
    s->e = ne;
    s->cap = cap;
  }
  s->e[s->n++] = *e;
  return 1;
}

/* Joliet stores names as UCS-2 big endian */
static void joliet_name(const U8 *p, unsigned n, char *out, size_t cap)
{
  U8 tmp[512];
  unsigned i, k = 0;
  if (n > 254) n = 254;
  for (i = 0; i + 1 < n; i += 2) {
    tmp[k++] = p[i + 1];
    tmp[k++] = p[i];
  }
  tmp[k] = 0;
  tmp[k + 1] = 0;
  zx_utf16_to_ansi(tmp, k, out, (unsigned)cap);
}

static void iso_name(const U8 *p, unsigned n, char *out, size_t cap)
{
  unsigned i, k = 0;
  while (n && p[n - 1] == ' ') n--;
  for (i = 0; i < n && k + 1 < cap; i++) {
    if (p[i] == ';') break;
    out[k++] = (char)p[i];
  }
  while (k && out[k - 1] == '.') k--;
  out[k] = 0;
}

static int walk(XArc *a, IsoAux *s, U64 lba, U64 len, const char *prefix,
                int joliet, int depth)
{
  U8 *buf;
  U64 pos = 0;
  if (depth > 32) return 1;
  buf = (U8 *)zx_alloc(2048);
  if (!buf) return 0;
  while (pos < len) {
    U8 recLen;
    if (!zx_seek(xf_file(a), lba * 2048 + pos)) { zx_free(buf); return 0; }
    if (zx_read(xf_file(a), buf, 2048) < 1) { zx_free(buf); return 0; }
    recLen = buf[0];
    if (recLen == 0) {
      /* records never straddle a sector: skip to the next one */
      pos = ((pos / 2048) + 1) * 2048;
      continue;
    }
    {
      U64 elba = rd32le(buf + 2);
      U64 esize = rd32le(buf + 10);
      unsigned flags = buf[25];
      unsigned nlen = buf[32];
      char name[Z7X_PATH_MAX];
      if (nlen == 1 && (buf[33] == 0 || buf[33] == 1)) { pos += recLen; continue; }
      if (33 + nlen > 2048) { pos += recLen; continue; }
      if (joliet) joliet_name(buf + 33, nlen, name, sizeof(name));
      else iso_name(buf + 33, nlen, name, sizeof(name));
      if (!name[0]) { pos += recLen; continue; }
      {
        char full[Z7X_PATH_MAX];
        IsoEnt e;
        zx_strcpy(full, sizeof(full), prefix);
        zx_strcat(full, sizeof(full), name);
        zx_memset(&e, 0, sizeof(e));
        e.lba = elba;
        e.size = esize;
        e.is_dir = (flags & 2) ? 1 : 0;
        if (!push(s, &e)) { zx_free(buf); return 0; }
        xf_add_entry(a, full, esize, esize, 0, 0, e.is_dir ? 0x10 : 0x20,
                     e.is_dir, 0);
        if (e.is_dir) {
          char sub[Z7X_PATH_MAX];
          zx_strcpy(sub, sizeof(sub), full);
          zx_strcat(sub, sizeof(sub), "\\");
          walk(a, s, elba, esize, sub, joliet, depth + 1);
        }
      }
    }
    pos += recLen;
  }
  zx_free(buf);
  return 1;
}

int xf_iso_open(XArc *a)
{
  U8 pvd[2048];
  U64 lba = 0, len = 0;
  int joliet = 0;
  IsoAux *s;

  if (!zx_seek(xf_file(a), 16 * 2048)) { xf_set_error(a, "image is too small"); return 1; }
  if (zx_read(xf_file(a), pvd, 2048) < 2048) { xf_set_error(a, "cannot read the volume descriptor"); return 1; }
  if (!(pvd[0] == 1 && pvd[1] == 'C' && pvd[2] == 'D' && pvd[3] == '0' && pvd[4] == '0' && pvd[5] == '1')) {
    xf_set_error(a, "no ISO9660 primary volume descriptor");
    return 1;
  }
  lba = rd32le(pvd + 156 + 2);
  len = rd32le(pvd + 156 + 10);

  /* look for a Joliet supplementary descriptor (type 2, escape %/@ or %/C) */
  {
    U64 sec;
    for (sec = 17; sec < 24; sec++) {
      U8 hdr[2048];
      if (!zx_seek(xf_file(a), sec * 2048)) break;
      if (zx_read(xf_file(a), hdr, 2048) < 2048) break;
      if (!(hdr[1] == 'C' && hdr[2] == 'D' && hdr[3] == '0' && hdr[4] == '0' && hdr[5] == '1')) break;
      if (hdr[0] == 255) break;
      if (hdr[0] == 2 && hdr[88] == '%' && hdr[89] == '/') {
        joliet = 1;
        lba = rd32le(hdr + 156 + 2);
        len = rd32le(hdr + 156 + 10);
        break;
      }
    }
  }

  s = (IsoAux *)zx_zalloc(sizeof(IsoAux));
  if (!s) { xf_set_error(a, "out of memory"); return 1; }
  xf_set_aux(a, s);
  if (!walk(a, s, lba, len, "", joliet, 0)) { xf_set_error(a, "cannot walk the directory tree"); return 1; }
  if (xf_arc_count(a) == 0) { xf_set_error(a, "the image is empty"); return 1; }
  return 0;
}

int xf_iso_extract(XArc *a, XSink *sink, unsigned idx)
{
  IsoAux *s = (IsoAux *)xf_aux(a);
  const XEntry *e = xf_entry(a, idx);
  if (!s || idx >= s->n || !e) return 2;
  if (e->is_dir || !s->e[idx].size) return 0;
  if (!xf_stream_copy(a, s->e[idx].lba * 2048, s->e[idx].size, sink)) {
    xf_set_error(a, "cannot read the image data");
    return 2;
  }
  return 0;
}
