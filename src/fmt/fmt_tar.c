/* fmt_tar.c -- read-only tar (ustar / GNU long names / pax path+size) */
#include "../xfmt.h"

typedef struct {
  U64 data;
  U64 size;
  unsigned type;
} TarEnt;

typedef struct { TarEnt *e; unsigned n, cap; } TarAux;

static int push(TarAux *t, const TarEnt *e)
{
  if (t->n == t->cap) {
    unsigned cap = t->cap ? t->cap * 2 : 64;
    TarEnt *ne = (TarEnt *)zx_alloc(sizeof(TarEnt) * cap);
    if (!ne) return 0;
    if (t->e) { zx_memcpy(ne, t->e, sizeof(TarEnt) * t->n); zx_free(t->e); }
    t->e = ne; t->cap = cap;
  }
  t->e[t->n++] = *e;
  return 1;
}

/* octal field, or base-256 when the high bit is set (GNU large sizes) */
static U64 octal(const U8 *p, unsigned n)
{
  U64 v = 0;
  unsigned i;
  if (n && (p[0] & 0x80)) {
    v = (U64)(p[0] & 0x7F);
    for (i = 1; i < n; i++) v = (v << 8) | p[i];
    return v;
  }
  for (i = 0; i < n; i++) {
    U8 c = p[i];
    if (c < '0' || c > '7') {
      if (c == ' ' || c == 0) break;
      continue;
    }
    v = v * 8 + (U64)(c - '0');
  }
  return v;
}

static void trim_space(char *s)
{
  size_t n = zx_strlen(s);
  while (n && (s[n - 1] == ' ' || s[n - 1] == 0)) s[--n] = 0;
}

int xf_tar_open(XArc *a)
{
  ZxFile *f = xf_file(a);
  U64 size = xf_arc_size(a);
  U64 pos = 0;
  U8 *hdr = (U8 *)zx_alloc(512);
  char longName[Z7X_PATH_MAX];
  char paxPath[Z7X_PATH_MAX];
  U64 paxSize;
  int havePax;
  TarAux *t;

  if (!hdr) { xf_set_error(a, "out of memory"); return 1; }
  t = (TarAux *)zx_zalloc(sizeof(TarAux));
  if (!t) { zx_free(hdr); xf_set_error(a, "out of memory"); return 1; }
  xf_set_aux(a, t);
  longName[0] = 0;
  paxPath[0] = 0;
  paxSize = 0;
  havePax = 0;

  while (pos + 512 <= size) {
    U64 dsize;
    unsigned type;
    char name[Z7X_PATH_MAX];
    int zero = 1, i;

    if (!zx_seek(f, pos) || zx_read(f, hdr, 512) != 512) break;
    for (i = 0; i < 512; i++) if (hdr[i]) { zero = 0; break; }
    if (zero) break;                       /* end-of-archive marker */

    dsize = octal(hdr + 124, 12);
    type = hdr[156];

    /* pax extended header: key=value lines in the payload */
    if (type == 'x' || type == 'X') {
      U64 p = pos + 512, endp = pos + 512 + dsize;
      if (dsize && dsize < (1u << 20) && endp <= size) {
        U8 *body = (U8 *)zx_alloc((size_t)dsize + 1);
        if (body && zx_seek(f, p) && zx_read(f, body, (U32)dsize) == dsize) {
          U64 o = 0;
          body[dsize] = 0;
          while (o < dsize) {
            U64 len = 0;
            U64 k = o;
            while (k < dsize && body[k] >= '0' && body[k] <= '9') {
              len = len * 10 + (U64)(body[k] - '0');
              k++;
            }
            while (k < dsize && body[k] == ' ') k++;
            if (len == 0 || o + len > dsize) break;
            if (k + 5 < o + len && zx_memcmp(body + k, "path=", 5) == 0) {
              unsigned n = (unsigned)(o + len - (k + 5));
              while (n && (body[k + 5 + n - 1] == '\n' || body[k + 5 + n - 1] == 0)) n--;
              if (n >= sizeof(paxPath)) n = sizeof(paxPath) - 1;
              zx_memcpy(paxPath, body + k + 5, n);
              paxPath[n] = 0;
            } else if (k + 5 < o + len && zx_memcmp(body + k, "size=", 5) == 0) {
              U64 v = 0;
              U64 q = k + 5;
              while (q < o + len && body[q] >= '0' && body[q] <= '9') {
                v = v * 10 + (U64)(body[q] - '0');
                q++;
              }
              paxSize = v;
              havePax = 1;
            }
            o += len;
          }
        }
        if (body) zx_free(body);
      }
      pos += 512 + ((dsize + 511) & ~(U64)511);
      continue;
    }
    if (type == 'g') {                     /* global pax header: ignore */
      pos += 512 + ((dsize + 511) & ~(U64)511);
      continue;
    }
    if (type == 'L') {                     /* GNU long name */
      if (dsize && dsize < sizeof(longName) && pos + 512 + dsize <= size) {
        if (zx_seek(f, pos + 512)) {
          U32 got = zx_read(f, longName, (U32)dsize);
          longName[got < sizeof(longName) ? got : sizeof(longName) - 1] = 0;
          trim_space(longName);
        }
      }
      pos += 512 + ((dsize + 511) & ~(U64)511);
      continue;
    }
    if (type == 'K') {                     /* GNU long link name: skip */
      pos += 512 + ((dsize + 511) & ~(U64)511);
      continue;
    }

    /* build the entry name: prefix + name, or the override */
    if (paxPath[0]) {
      zx_strcpy(name, sizeof(name), paxPath);
      paxPath[0] = 0;
    } else if (longName[0]) {
      zx_strcpy(name, sizeof(name), longName);
      longName[0] = 0;
    } else {
      char prefix[156];
      unsigned n = 0, i2;
      zx_memset(prefix, 0, sizeof(prefix));
      zx_memcpy(prefix, hdr + 345, 155);
      trim_space(prefix);
      if (prefix[0]) {
        zx_strcpy(name, sizeof(name), prefix);
        zx_strcat(name, sizeof(name), "\\");
      } else name[0] = 0;
      {
        char base[101];
        zx_memset(base, 0, sizeof(base));
        zx_memcpy(base, hdr, 100);
        trim_space(base);
        zx_strcat(name, sizeof(name), base);
      }
      (void)n; (void)i2;
    }
    if (havePax) { dsize = paxSize; havePax = 0; paxSize = 0; }

    /* normalise separators and drop trailing slashes */
    {
      unsigned i2, k = 0;
      char clean[Z7X_PATH_MAX];
      for (i2 = 0; name[i2] && k + 1 < sizeof(clean); i2++)
        clean[k++] = (name[i2] == '/') ? '\\' : name[i2];
      while (k && clean[k - 1] == '\\') k--;
      clean[k] = 0;
      if (k) {
        TarEnt e;
        int is_dir = (type == '5');
        zx_memset(&e, 0, sizeof(e));
        e.data = pos + 512;
        e.size = is_dir ? 0 : dsize;
        e.type = type;
        if (type == 0 || type == '0' || is_dir || type == '7' || type == 0x20) {
          if (push(t, &e)) {
            xf_add_entry(a, clean, e.size, e.size,
                         octal(hdr + 136, 12) * 10000000ULL + 116444736000000000ULL,
                         0, is_dir ? 0x10 : 0x20 + (octal(hdr + 100, 8) & 0x0F),
                         is_dir, 0);
          }
        }
      }
    }
    pos += 512 + ((dsize + 511) & ~(U64)511);
  }
  zx_free(hdr);
  if (xf_arc_count(a) == 0) { xf_set_error(a, "the tar contains no entries"); return 1; }
  return 0;
}

int xf_tar_extract(XArc *a, XSink *sink, unsigned idx)
{
  TarAux *t = (TarAux *)xf_aux(a);
  const XEntry *e = xf_entry(a, idx);
  if (!t || idx >= t->n || !e) return 2;
  if (e->is_dir) return 0;
  if (t->e[idx].size == 0) return 0;
  if (!xf_stream_copy(a, t->e[idx].data, t->e[idx].size, sink)) {
    xf_set_error(a, "cannot read the tar payload");
    return 2;
  }
  return 0;
}
