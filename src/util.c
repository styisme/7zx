/* util.c -- buffers, 7z number encoding, CRC, strings, paths, item list.
 * No libc dependency: only the zx_* platform layer and the LZMA SDK raw CRC.
 */
#include "z7x.h"
#include "7zCrc.h"

/* ------------------------------------------------------------------ memory */
void *zx_memcpy(void *dst, const void *src, size_t n)
{
  U8 *d = (U8 *)dst;
  const U8 *s = (const U8 *)src;
  while (n--) *d++ = *s++;
  return dst;
}

void *zx_memmove(void *dst, const void *src, size_t n)
{
  U8 *d = (U8 *)dst;
  const U8 *s = (const U8 *)src;
  if (d == s || n == 0) return dst;
  if (d < s) { size_t i; for (i = 0; i < n; i++) d[i] = s[i]; }
  else { while (n) { n--; d[n] = s[n]; } }
  return dst;
}

void *zx_memset(void *dst, int c, size_t n)
{
  U8 *d = (U8 *)dst;
  while (n--) *d++ = (U8)c;
  return dst;
}

int zx_memcmp(const void *a, const void *b, size_t n)
{
  const U8 *x = (const U8 *)a, *y = (const U8 *)b;
  while (n--) {
    if (*x != *y) return (int)*x - (int)*y;
    x++; y++;
  }
  return 0;
}

/* ------------------------------------------------------------------ buffer */
void zx_buf_init(ZxBuf *b)
{
  b->p = NULL;
  b->len = 0;
  b->cap = 0;
  b->oom = 0;
}

void zx_buf_free(ZxBuf *b)
{
  if (b->p) zx_free(b->p);
  zx_buf_init(b);
}

Bool zx_buf_reserve(ZxBuf *b, size_t extra)
{
  size_t need, cap;
  U8 *np;
  if (b->oom) return 0;
  need = b->len + extra;
  if (need < b->len) { b->oom = 1; return 0; }
  if (need <= b->cap) return 1;
  cap = b->cap ? b->cap : 256;
  while (cap < need) {
    size_t next = cap * 2;
    if (next < cap) { cap = need; break; }
    cap = next;
  }
  np = (U8 *)zx_alloc(cap);
  if (!np) { b->oom = 1; return 0; }
  if (b->p) {
    zx_memcpy(np, b->p, b->len);
    zx_free(b->p);
  }
  b->p = np;
  b->cap = cap;
  return 1;
}

void zx_buf_add(ZxBuf *b, const void *data, size_t n)
{
  if (!n) return;
  if (!zx_buf_reserve(b, n)) return;
  zx_memcpy(b->p + b->len, data, n);
  b->len += n;
}

void zx_buf_u8(ZxBuf *b, U32 v)
{
  U8 c = (U8)v;
  zx_buf_add(b, &c, 1);
}

void zx_buf_u32(ZxBuf *b, U32 v)
{
  U8 t[4];
  t[0] = (U8)v; t[1] = (U8)(v >> 8); t[2] = (U8)(v >> 16); t[3] = (U8)(v >> 24);
  zx_buf_add(b, t, 4);
}

void zx_buf_u64(ZxBuf *b, U64 v)
{
  U8 t[8];
  int i;
  for (i = 0; i < 8; i++) t[i] = (U8)(v >> (8 * i));
  zx_buf_add(b, t, 8);
}

/* 7z variable length number: leading one bits of the first byte count the
 * number of following little-endian bytes (same rule as 7zArcIn.c ReadNumber). */
void zx_buf_num(ZxBuf *b, U64 value)
{
  U8 firstByte = 0;
  U8 mask = 0x80;
  int i;
  for (i = 0; i < 8; i++) {
    if (value < (((U64)1) << (7 * (i + 1)))) {
      firstByte |= (U8)(value >> (8 * i));
      break;
    }
    firstByte |= mask;
    mask >>= 1;
  }
  zx_buf_u8(b, firstByte);
  for (; i > 0; i--) {
    zx_buf_u8(b, (U32)(value & 0xFF));
    value >>= 8;
  }
}

/* 7z bit vector: item i is bit (0x80 >> (i & 7)) of byte (i >> 3) */
void zx_buf_bits(ZxBuf *b, const U8 *flags, size_t nItems)
{
  size_t nBytes = (nItems + 7) >> 3;
  size_t i;
  U8 cur = 0;
  for (i = 0; i < nBytes; i++) {
    size_t j;
    cur = 0;
    for (j = 0; j < 8; j++) {
      size_t idx = i * 8 + j;
      if (idx >= nItems) break;
      if (flags[idx]) cur |= (U8)(0x80 >> j);
    }
    zx_buf_u8(b, cur);
  }
}

void zx_buf_patch_u32(ZxBuf *b, size_t at, U32 v)
{
  if (at + 4 > b->len) return;
  b->p[at] = (U8)v; b->p[at + 1] = (U8)(v >> 8);
  b->p[at + 2] = (U8)(v >> 16); b->p[at + 3] = (U8)(v >> 24);
}

void zx_buf_patch_u64(ZxBuf *b, size_t at, U64 v)
{
  int i;
  if (at + 8 > b->len) return;
  for (i = 0; i < 8; i++) b->p[at + i] = (U8)(v >> (8 * i));
}

/* --------------------------------------------------------------------- crc */
void zx_crc_init(void)
{
  CrcGenerateTable();
}

U32 zx_crc32(U32 crc, const void *data, size_t n)
{
  U32 c = crc ^ 0xFFFFFFFFu;
  c = CrcUpdate(c, data, n);
  return c ^ 0xFFFFFFFFu;
}

/* ----------------------------------------------------------------- strings */
size_t zx_strlen(const char *s)
{
  size_t n = 0;
  if (!s) return 0;
  while (s[n]) n++;
  return n;
}

int zx_streq(const char *a, const char *b)
{
  while (*a && *a == *b) { a++; b++; }
  return *a == *b;
}

static char lower_ascii(char c)
{
  if (c >= 'A' && c <= 'Z') return (char)(c + 32);
  return c;
}

int zx_streq_no_case(const char *a, const char *b)
{
  while (*a && lower_ascii(*a) == lower_ascii(*b)) { a++; b++; }
  return lower_ascii(*a) == lower_ascii(*b);
}

void zx_strcpy(char *dst, size_t cap, const char *src)
{
  size_t i = 0;
  if (!cap) return;
  while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
  dst[i] = 0;
}

void zx_strcat(char *dst, size_t cap, const char *src)
{
  size_t n = zx_strlen(dst);
  if (n + 1 >= cap) return;
  zx_strcpy(dst + n, cap - n, src);
}

char *zx_strrchr(const char *s, int c)
{
  const char *last = NULL;
  if (!s) return NULL;
  for (; *s; s++) if (*s == (char)c) last = s;
  return (char *)last;
}

int zx_path_is_abs(const char *p)
{
  if (!p || !*p) return 0;
  if (p[0] == '\\' || p[0] == '/') return 1;
  if (p[1] == ':') return 1;
  return 0;
}

void zx_path_join(char *dst, size_t cap, const char *dir, const char *name)
{
  size_t n;
  zx_strcpy(dst, cap, dir);
  n = zx_strlen(dst);
  if (n && dst[n - 1] != '\\' && dst[n - 1] != '/') {
    char sep[2];
    sep[0] = Z7X_SEP_CH;
    sep[1] = 0;
    zx_strcat(dst, cap, sep);
  }
  zx_strcat(dst, cap, name);
}

void zx_path_to_backslash(char *p)
{
  for (; p && *p; p++) if (*p == '/') *p = '\\';
}

void zx_path_to_native(char *p)
{
#ifdef Z7X_NATIVE_FWD
  for (; p && *p; p++) if (*p == '\\') *p = '/';
#else
  (void)p;
#endif
}

void zx_path_to_forward(char *p)
{
  for (; p && *p; p++) if (*p == '\\') *p = '/';
}

const char *zx_path_base(const char *p)
{
  const char *b = p;
  if (!p) return "";
  for (; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
  return b;
}

const char *zx_path_ext(const char *p)
{
  const char *base = zx_path_base(p);
  const char *dot = zx_strrchr(base, '.');
  return dot ? dot : base + zx_strlen(base);
}

/* ------------------------------------------------------------------- items */
int zx_item_add(ZxItem **arr, unsigned *count, unsigned *cap,
                const char *disk, const char *arc, U64 size,
                U32 attrib, U64 mtime, Bool is_dir)
{
  ZxItem *np;
  unsigned newCap;
  if (*count == *cap) {
    newCap = *cap ? *cap * 2 : 64;
    np = (ZxItem *)zx_alloc((size_t)newCap * sizeof(ZxItem));
    if (!np) return 0;
    if (*arr) {
      zx_memcpy(np, *arr, (size_t)(*count) * sizeof(ZxItem));
      zx_free(*arr);
    }
    *arr = np;
    *cap = newCap;
  }
  np = &(*arr)[*count];
  zx_strcpy(np->disk, Z7X_PATH_MAX, disk);
  zx_strcpy(np->arc, Z7X_PATH_MAX, arc);
  np->size = size;
  np->attrib = attrib;
  np->mtime = mtime;
  np->crc = 0;
  np->is_dir = is_dir;
  (*count)++;
  return 1;
}

/* Component wise compare so that a parent always precedes its children and a
 * directory precedes a file of the same name (7-Zip ordering). */
static int item_cmp(const ZxItem *x, const ZxItem *y)
{
  const char *p = x->arc, *q = y->arc;
  for (;;) {
    const char *pe = p, *qe = q;
    size_t pl, ql, lim;
    int r;
    while (*pe && *pe != '\\') pe++;
    while (*qe && *qe != '\\') qe++;
    pl = (size_t)(pe - p);
    ql = (size_t)(qe - q);
    lim = pl < ql ? pl : ql;
    r = zx_memcmp(p, q, lim);
    if (r) return r;
    if (pl != ql) return pl < ql ? -1 : 1;
    if (!*pe && !*qe) {
      if (x->is_dir == y->is_dir) return 0;
      return x->is_dir ? -1 : 1;
    }
    if (!*pe) return -1;
    if (!*qe) return 1;
    p = pe + 1;
    q = qe + 1;
  }
}

static void merge_sort(ZxItem *a, ZxItem *tmp, unsigned n)
{
  unsigned mid, i, j, k;
  if (n < 2) return;
  mid = n / 2;
  merge_sort(a, tmp, mid);
  merge_sort(a + mid, tmp, n - mid);
  i = 0; j = mid; k = 0;
  while (i < mid && j < n) {
    if (item_cmp(&a[i], &a[j]) <= 0) tmp[k++] = a[i++];
    else tmp[k++] = a[j++];
  }
  while (i < mid) tmp[k++] = a[i++];
  while (j < n) tmp[k++] = a[j++];
  for (i = 0; i < n; i++) a[i] = tmp[i];
}

void zx_items_sort(ZxItem *arr, unsigned count)
{
  ZxItem *tmp;
  if (count < 2) return;
  tmp = (ZxItem *)zx_alloc((size_t)count * sizeof(ZxItem));
  if (!tmp) return;              /* unsorted is still a valid archive */
  merge_sort(arr, tmp, count);
  zx_free(tmp);
}

/* Case-insensitive DOS style wildcard match: '*' any run, '?' one character. */
int zx_wild_match(const char *pat, const char *name)
{
  while (*pat) {
    if (*pat == '*') {
      pat++;
      if (!*pat) return 1;
      for (;;) {
        if (zx_wild_match(pat, name)) return 1;
        if (!*name) return 0;
        name++;
      }
    }
    if (*pat == '?') {
      if (!*name) return 0;
      pat++;
      name++;
      continue;
    }
    if (!*name) return 0;
    {
      char a = *pat, b = *name;
      if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
      if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
      if (a != b) return 0;
    }
    pat++;
    name++;
  }
  return *name == 0;
}

int zx_has_wildcard(const char *s)
{
  for (; *s; s++)
    if (*s == '*' || *s == '?') return 1;
  return 0;
}

/* ------------------------------------------------------------ file helper */
int zx_mkdir_all(const char *path)
{
  char tmp[Z7X_PATH_MAX];
  size_t n, i;

  zx_strcpy(tmp, sizeof(tmp), path);
  n = zx_strlen(tmp);
  while (n > 1 && (tmp[n - 1] == '\\' || tmp[n - 1] == '/')) tmp[--n] = 0;
  for (i = 1; i < n; i++) {
    if (tmp[i] == '\\' || tmp[i] == '/') {
      char c = tmp[i];
      tmp[i] = 0;
      if (tmp[0] && !zx_exists(tmp)) zx_mkdir(tmp);
      tmp[i] = c;
    }
  }
  if (zx_exists(tmp)) return 1;
  return zx_mkdir(tmp);
}

int zx_rmdir_tree(const char *path)
{
  ZxDirIter it;
  U64 size = 0, mtime = 0;
  U32 attrib = 0;
  Bool isDir = 0;
  int ok = 1;

  if (!zx_stat(path, &size, &attrib, &mtime, &isDir)) return 1;   /* gone already */
  if (!isDir) return zx_unlink(path);
  if (!zx_dir_open(&it, path)) return 0;
  for (;;) {
    char child[Z7X_PATH_MAX];
    int r = zx_dir_next(&it);
    if (r == 0) break;
    if (r < 0) { ok = 0; break; }
    if (zx_streq(it.name, ".") || zx_streq(it.name, "..")) continue;
    zx_path_join(child, sizeof(child), path, it.name);
    if (!zx_rmdir_tree(child)) ok = 0;
  }
  zx_dir_close(&it);
  if (!zx_rmdir(path)) ok = 0;
  return ok;
}

int zx_copy_file(const char *src, const char *dst, U64 mtime, U32 attrib)
{
  ZxFile in, out;
  U8 *buf;
  int ok = 1;

  if (!zx_open_read(&in, src)) return 0;
  if (!zx_open_new(&out, dst)) { zx_close(&in); return 0; }
  buf = (U8 *)zx_alloc(64 * 1024);
  if (!buf) { zx_close(&in); zx_close(&out); return 0; }
  for (;;) {
    U32 got = zx_read(&in, buf, 64 * 1024);
    if (got == 0) break;
    if (!zx_write(&out, buf, got)) { ok = 0; break; }
  }
  zx_free(buf);
  zx_close(&in);
  zx_close(&out);
  if (!ok) return 0;
  if (mtime) zx_set_mtime(dst, mtime);
  if (attrib) zx_set_attrib(dst, attrib);
  return 1;
}

/* ---------------------------------------------------- output / progress */
static void (*g_outSink)(const char *p, size_t n);
static void (*g_progress)(const char *item, unsigned done, unsigned total);
static int  (*g_cancel)(void);

void zx_set_output_sink(void (*fn)(const char *p, size_t n)) { g_outSink = fn; }
void *zx_output_sink(void) { return (void *)g_outSink; }

void zx_set_progress(void (*fn)(const char *item, unsigned done, unsigned total))
{
  g_progress = fn;
}

void zx_set_cancel(int (*fn)(void)) { g_cancel = fn; }

void zx_progress(const char *item, unsigned done, unsigned total)
{
  if (g_progress) g_progress(item, done, total);
}

int zx_cancelled(void) { return g_cancel ? g_cancel() : 0; }
