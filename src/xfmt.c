/* xfmt.c -- read-only container dispatcher + single stream formats
 *
 * Formats that hold exactly one byte stream (gzip / bzip2 / xz / lzma) are
 * handled here; the multi-entry containers live in src/fmt/*.c.  Nothing in
 * this file writes 7z; writing stays in create.c.
 */
#include "xfmt.h"

#include "../third_party/lzma-sdk/C/LzmaDec.h"
#include "../third_party/lzma-sdk/C/Xz.h"
#include "../third_party/lzma-sdk/C/XzCrc64.h"

struct XArc {
  int   fmt;
  ZxFile f;
  int   f_open;
  U64   size;
  char  path[Z7X_PATH_MAX];
  char  temp[Z7X_PATH_MAX];      /* concatenated parts, or gunzipped tar */
  char  pw[128];
  XEntry *ent;
  unsigned n, cap;
  void *aux;
  char  err[192];
  U64   data_off;                /* first payload byte (single stream) */
  U64   usize;                   /* declared uncompressed size, 0 = unknown */
  char  inner_name[256];
};

int xf_file_sink_write(void *h, const void *data, size_t n);

/* ------------------------------------------------------------------ helpers */
static size_t s_len(const char *s) { return zx_strlen(s); }

void xf_set_error(XArc *a, const char *msg)
{
  if (a && msg) zx_strcpy(a->err, sizeof(a->err), msg);
}

ZxFile *xf_file(XArc *a) { return &a->f; }
void   xf_set_aux(XArc *a, void *p) { if (a) a->aux = p; }
unsigned xf_arc_count(XArc *a) { return a ? a->n : 0; }
U64   xf_arc_size(XArc *a) { return a ? a->size : 0; }
const char *xf_password(XArc *a) { return a ? a->pw : ""; }

/* zip / cab store MS-DOS date+time; FILETIME counts 100 ns ticks from 1601 */
U64 xf_dos_time(U32 d, U32 t)
{
  U32 y = 1980 + ((d >> 9) & 0x7F);
  U32 mo = (d >> 5) & 0x0F;
  U32 dd = d & 0x1F;
  U32 hh = (t >> 11) & 0x1F;
  U32 mi = (t >> 5) & 0x3F;
  U32 ss = (t & 0x1F) * 2;
  U64 days, secs;
  U32 mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
  U32 i, yy;

  if (mo < 1 || mo > 12 || dd < 1 || dd > 31 || y < 1601) return 0;
  days = 0;
  for (yy = 1601; yy < y; yy++) {
    int leap = ((yy % 4 == 0 && yy % 100 != 0) || yy % 400 == 0);
    days += (U64)(leap ? 366 : 365);
  }
  if ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) mdays[1] = 29;
  for (i = 1; i < mo; i++) days += mdays[i - 1];
  days += dd - 1;
  secs = days * 86400u + (U64)hh * 3600u + (U64)mi * 60u + ss;
  return secs * 10000000u;   /* days are already counted from 1601 */
}
void   *xf_aux(XArc *a)  { return a->aux; }

int xf_mask_hit(const char *name, char **masks, unsigned n_masks)
{
  unsigned i;
  if (!n_masks) return 1;
  for (i = 0; i < n_masks; i++)
    if (zx_wild_match(masks[i], name) ||
        zx_wild_match(masks[i], zx_path_base(name)))
      return 1;
  return 0;
}

int xf_add_entry(XArc *a, const char *name, U64 size, U64 packed, U64 mtime,
                 U32 crc, U32 attrib, int is_dir, int has_crc)
{
  XEntry *e;
  if (a->n == a->cap) {
    unsigned ncap = a->cap ? a->cap * 2 : 64;
    XEntry *na = (XEntry *)zx_alloc(sizeof(XEntry) * ncap);
    if (!na) return 0;
    if (a->ent) {
      zx_memcpy(na, a->ent, sizeof(XEntry) * a->n);
      zx_free(a->ent);
    }
    a->ent = na;
    a->cap = ncap;
  }
  e = &a->ent[a->n++];
  zx_memset(e, 0, sizeof(*e));
  zx_strcpy(e->name, sizeof(e->name), name);
  e->size = size;
  e->packed = packed;
  e->mtime = mtime;
  e->crc = crc;
  e->attrib = attrib;
  e->is_dir = (U8)(is_dir ? 1 : 0);
  e->has_crc = (U8)(has_crc ? 1 : 0);
  return 1;
}

static const char *ext_of(const char *p)
{
  const char *e = zx_path_ext(p);
  return e ? e : "";
}

static int ext_is(const char *p, const char *e)
{
  return zx_streq_no_case(ext_of(p), e);
}

const char *xf_format_name(int fmt)
{
  switch (fmt) {
    case XF_ZIP:  return "ZIP";
    case XF_TAR:  return "TAR";
    case XF_GZ:   return "gzip";
    case XF_BZ2:  return "bzip2";
    case XF_XZ:   return "xz";
    case XF_LZMA: return "lzma";
    case XF_ISO:  return "ISO";
    case XF_CAB:  return "CAB";
    case XF_ZSTD: return "ZSTD";
    case XF_RAR:  return "RAR";
    case XF_LZH:  return "LZH";
    case XF_AR:   return "ar";
    case XF_CPIO: return "cpio";
    case XF_ZCMP: return ".Z";
    case XF_SPLIT:return "split";
    default:      return "7z";
  }
}

/* signature sniffing; the extension is only a fallback */
static int lzh_method_byte(U8 c)
{
  return c == 'l' || c == 'z' || c == 'k' || c == 'p';
}

static int sniff(const char *path)
{
  ZxFile f;
  U8 b[512];
  U32 got = 0;
  int fmt = XF_NONE;

  if (!zx_open_read(&f, path)) return XF_NONE;
  got = zx_read(&f, b, sizeof(b));
  zx_close(&f);
  if (got >= 6 && b[0] == '7' && b[1] == 'z' && b[2] == 0xBC &&
      b[3] == 0xAF && b[4] == 0x27 && b[5] == 0x1C)
    return XF_NONE;                       /* the 7z engine owns this one */
  if (got >= 4 && b[0] == 'P' && b[1] == 'K' &&
      ((b[2] == 3 && b[3] == 4) || (b[2] == 5 && b[3] == 6) ||
       (b[2] == 7 && b[3] == 8)))
    return XF_ZIP;
  if (got >= 2 && b[0] == 0x1F && b[1] == 0x8B) return XF_GZ;
  if (got >= 3 && b[0] == 'B' && b[1] == 'Z' && b[2] == 'h') return XF_BZ2;
  if (got >= 6 && b[0] == 0xFD && b[1] == '7' && b[2] == 'z' &&
      b[3] == 'X' && b[4] == 'Z' && b[5] == 0)
    return XF_XZ;
  if (got >= 262 && b[257] == 'u' && b[258] == 's' && b[259] == 't' &&
      b[260] == 'a' && b[261] == 'r')
    return XF_TAR;
  if (got >= 4 && b[0] == 'M' && b[1] == 'S' && b[2] == 'C' && b[3] == 'F')
    return XF_CAB;
  if (got >= 4 && b[0] == 0x28 && b[1] == 0xB5 && b[2] == 0x2F && b[3] == 0xFD)
    return XF_ZSTD;
  if (got >= 7 && b[0] == 'R' && b[1] == 'a' && b[2] == 'r' && b[3] == '!' &&
      b[4] == 0x1A && b[5] == 0x07)
    return XF_RAR;
  if (got >= 8 && b[0] == '!' && b[1] == '<' && b[2] == 'a' && b[3] == 'r' &&
      b[4] == 'c' && b[5] == 'h' && b[6] == '>' && b[7] == '\n')
    return XF_AR;
  if (got >= 6 && b[0] == '0' && b[1] == '7' && b[2] == '0' && b[3] == '7' &&
      b[4] == '0' && (b[5] == '1' || b[5] == '2' || b[5] == '7'))
    return XF_CPIO;
  if (got >= 2 && b[0] == 0x1F && b[1] == 0x9D) return XF_ZCMP;
  /* LHA: a record length followed by "-lh..", "-lz..", "-lk.." or "-pm.." */
  if (got >= 9 && b[2] == '-' && lzh_method_byte(b[3])) return XF_LZH;
  if (got >= 9 && (b[0] & 0x80) && b[2] == '-' && lzh_method_byte(b[3]))
    return XF_LZH;
  if (got >= 9 && (b[0] & 0x80) && b[3] == '-' && lzh_method_byte(b[4]))
    return XF_LZH;
  if (got >= 16) {
    /* the ISO9660 primary volume descriptor sits at offset 0x8000 */
    ZxFile g;
    U8 v[7];
    if (zx_open_read(&g, path)) {
      int ok = 0;
      if (zx_seek(&g, 0x8000) && zx_read(&g, v, 7) == 7 &&
          v[1] == 'C' && v[2] == 'D' && v[3] == '0' && v[4] == '0' && v[5] == '1')
        ok = 1;
      zx_close(&g);
      if (ok) return XF_ISO;
    }
  }

  /* signature-less / ambiguous: go by name */
  if (ext_is(path, ".zip") || ext_is(path, ".jar") || ext_is(path, ".xpi") ||
      ext_is(path, ".docx") || ext_is(path, ".xlsx") || ext_is(path, ".apk"))
    return XF_ZIP;
  if (ext_is(path, ".tar")) return XF_TAR;
  if (ext_is(path, ".gz") || ext_is(path, ".tgz")) return XF_GZ;
  if (ext_is(path, ".bz2") || ext_is(path, ".tbz2") || ext_is(path, ".tbz"))
    return XF_BZ2;
  if (ext_is(path, ".xz") || ext_is(path, ".txz")) return XF_XZ;
  if (ext_is(path, ".lzma")) return XF_LZMA;
  if (ext_is(path, ".iso")) return XF_ISO;
  if (ext_is(path, ".cab")) return XF_CAB;
  if (ext_is(path, ".zst") || ext_is(path, ".tzst")) return XF_ZSTD;
  if (ext_is(path, ".rar")) return XF_RAR;
  if (ext_is(path, ".lzh") || ext_is(path, ".lha")) return XF_LZH;
  if (ext_is(path, ".cpio")) return XF_CPIO;
  if (ext_is(path, ".z")) return XF_ZCMP;
  if (ext_is(path, ".ar") || ext_is(path, ".deb") || ext_is(path, ".a") ||
      ext_is(path, ".udeb")) return XF_AR;
  fmt = (got >= 1 && (b[0] < 0xE1)) ? XF_LZMA : XF_NONE;
  return fmt;
}

int xf_format_of(const char *path)
{
  int fmt;
  char base[Z7X_PATH_MAX];
  unsigned n;

  if (!path) return XF_NONE;
  /* ".001" style split volumes: concatenate first, then look inside */
  n = (unsigned)s_len(path);
  if (n > 4 && path[n - 4] == '.' && path[n - 3] == '0' &&
      path[n - 2] == '0' && path[n - 1] == '1') {
    /* 7z volumes belong to the main engine; everything else gets joined */
    if (sniff(path) == XF_NONE) return XF_NONE;
    return XF_SPLIT;
  }
  fmt = sniff(path);
  (void)base;
  return fmt;
}

int xf_supported(const char *path)
{
  int fmt = xf_format_of(path);
  if (fmt == XF_NONE) return 0;
  if (fmt == XF_SPLIT) return 1;
  return 1;
}

/* ------------------------------------------------------------- gzip pieces */
typedef struct {
  XSink *sink;
  int    err;
  U64    produced;
} GzOut;

static int gz_sink(void *h, const U8 *data, size_t n)
{
  GzOut *o = (GzOut *)h;
  o->produced += n;
  if (o->sink && o->sink->write && !o->sink->write(o->sink->h, data, n)) {
    o->err = 1;
    return 0;
  }
  return 1;
}

static U64 le32(const U8 *p)
{
  return (U64)p[0] | ((U64)p[1] << 8) | ((U64)p[2] << 16) | ((U64)p[3] << 24);
}

/* gzip: header, then raw deflate; concatenated members are appended */
static int gz_decode(XArc *a, ZxFile *f, U64 start, XSink *sink, U64 *out_size)
{
  U8 hdr[10];
  U64 pos = start, produced = 0;
  int members = 0;

  for (;;) {
    U8 flags;
    U32 got;
    GzOut o;

    if (!zx_seek(f, pos)) break;
    got = zx_read(f, hdr, 10);
    if (got < 10) break;
    if (hdr[0] != 0x1F || hdr[1] != 0x8B || hdr[2] != 8) break;
    flags = hdr[3];
    pos += 10;
    if (flags & 4) {                       /* FEXTRA */
      U8 x[2];
      if (!zx_seek(f, pos) || zx_read(f, x, 2) < 2) break;
      pos += 2 + (U64)x[0] + ((U64)x[1] << 8);
    }
    if (flags & 8) {                       /* FNAME */
      U8 c;
      for (;;) {
        if (!zx_seek(f, pos) || zx_read(f, &c, 1) < 1) return 2;
        pos++;
        if (!c) break;
      }
    }
    if (flags & 16) {                      /* FCOMMENT */
      U8 c;
      for (;;) {
        if (!zx_seek(f, pos) || zx_read(f, &c, 1) < 1) return 2;
        pos++;
        if (!c) break;
      }
    }
    if (flags & 2) pos += 2;               /* FHCRC */
    if (!zx_seek(f, pos)) break;
    o.sink = sink;
    o.err = 0;
    o.produced = 0;
    {
      U64 used = 0;
      int rc = zx_inflate_raw(f, gz_sink, &o, &o.produced, &used, NULL, 0);
      if (rc != 0 || o.err) return rc ? rc : 2;
      pos += used;
      produced += o.produced;
    }
    members++;
    /* trailer: CRC32 + ISIZE */
    pos += 8;
    if (!zx_seek(f, pos)) break;
    if (zx_read(f, hdr, 2) < 2 || hdr[0] != 0x1F || hdr[1] != 0x8B) break;
    /* rewind the two bytes we just peeked */
    pos += 0;
    if (!zx_seek(f, pos)) break;
  }
  if (!members) return 2;
  if (out_size) *out_size = produced;
  return 0;
}

/* ---------------------------------------------------------- xz / lzma alone */
static void *SzAllocX(ISzAllocPtr p, size_t size) { (void)p; return zx_alloc(size); }
static void  SzFreeX(ISzAllocPtr p, void *addr)   { (void)p; zx_free(addr); }
static const ISzAlloc g_alloc_x = { SzAllocX, SzFreeX };

static int xz_decode(XArc *a, ZxFile *f, U64 start, XSink *sink, U64 *out_size)
{
  CXzUnpacker st;
  U8 *out;
  U8 *in = NULL;
  U64 size = xf_arc_size(a);
  U64 total = 0;
  SizeT srcLen;
  int rc = 2;

  if (size <= start || size - start > (U64)(1u << 30)) {
    xf_set_error(a, "xz stream too large or empty for this build");
    return 2;
  }
  in = (U8 *)zx_alloc((size_t)(size - start));
  out = (U8 *)zx_alloc(1 << 16);
  if (!in || !out) { zx_free(in); zx_free(out); return 2; }
  if (!zx_seek(f, start) || zx_read(f, in, (U32)(size - start)) != size - start) {
    zx_free(in); zx_free(out); return 2;
  }
  srcLen = (SizeT)(size - start);
  {
    static int crc64_ready = 0;
    if (!crc64_ready) { Crc64GenerateTable(); crc64_ready = 1; }
  }
  XzUnpacker_Construct(&st, &g_alloc_x);
  for (;;) {
    SizeT outLen = 1 << 16;
    SizeT consumed = srcLen;
    ECoderStatus status = CODER_STATUS_NOT_FINISHED;
    SRes res;
    if (!srcLen) break;
    res = XzUnpacker_Code(&st, out, &outLen, in + ((size - start) - srcLen),
                          &consumed, 1, CODER_FINISH_ANY, &status);
    if (res != SZ_OK) { rc = 2; break; }
    if (outLen) {
      total += outLen;
      if (sink && sink->write && !sink->write(sink->h, out, outLen)) { rc = 3; break; }
    }
    srcLen -= consumed;
    if (status == CODER_STATUS_FINISHED_WITH_MARK) { rc = 0; break; }
    if (!consumed) break;
    if (!srcLen) { rc = XzUnpacker_IsStreamWasFinished(&st) ? 0 : 1; break; }
  }
  if (rc == 0 && !XzUnpacker_IsStreamWasFinished(&st)) rc = 1;
  XzUnpacker_Free(&st);
  zx_free(in);
  zx_free(out);
  if (out_size) *out_size = total;
  return rc;
}

static int lzma_decode(XArc *a, ZxFile *f, U64 start, XSink *sink, U64 *out_size)
{
  U8 hdr[13];
  U64 usize;
  U8 *props;
  U8 *in = (U8 *)zx_alloc(1 << 16);
  U8 *out = (U8 *)zx_alloc(1 << 16);
  CLzmaDec st;
  int rc = 2;
  U64 total = 0;
  U64 pos = start;
  int finished = 0;

  (void)a;
  if (!in || !out) { zx_free(in); zx_free(out); return 2; }
  if (!zx_seek(f, pos) || zx_read(f, hdr, 13) < 13) {
    zx_free(in); zx_free(out); return 2;
  }
  props = hdr;
  usize = 0;
  {
    int i;
    for (i = 0; i < 8; i++) usize |= (U64)hdr[5 + i] << (8 * i);
  }
  pos += 13;
  LzmaDec_Construct(&st);
  if (LzmaDec_Allocate(&st, props, 5, &g_alloc_x) != SZ_OK) {
    zx_free(in); zx_free(out); return 2;
  }
  LzmaDec_Init(&st);
  for (;;) {
    U32 got, inLen;
    SizeT outLen = 1 << 16, inUsed;
    ELzmaStatus status = LZMA_STATUS_NOT_FINISHED;

    if (!zx_seek(f, pos)) break;
    got = zx_read(f, in, 1 << 16);
    if (!got) break;
    inLen = got;
    pos += got;
    inUsed = inLen;
    {
      SRes res = LzmaDec_DecodeToBuf(&st, out, &outLen, in, &inUsed,
                                     LZMA_FINISH_ANY, &status);
      if (res != SZ_OK) { rc = 2; break; }
    }
    if (outLen) {
      total += outLen;
      if (sink && sink->write && !sink->write(sink->h, out, outLen)) { rc = 3; break; }
    }
    if (status == LZMA_STATUS_FINISHED_WITH_MARK ||
        (usize != 0xFFFFFFFFFFFFFFFFULL && total >= usize)) {
      rc = 0;
      finished = 1;
      break;
    }
    if (!outLen && !inUsed) break;
    if (inUsed < inLen) {
      U32 keep = (U32)(inLen - inUsed);
      zx_memmove(in, in + inUsed, keep);
      pos -= keep;
    }
  }
  if (!finished) rc = rc == 3 ? 3 : 1;
  LzmaDec_Free(&st, &g_alloc_x);
  zx_free(in);
  zx_free(out);
  if (out_size) *out_size = total;
  return rc;
}

/* ------------------------------------------------------------------ split */
/* ".001" volumes: concatenate into a temp file next to the archive, then
 * treat the result like any other container. */
static int join_parts(XArc *a)
{
  char base[Z7X_PATH_MAX];
  unsigned n, part;
  ZxFile out, in;
  U8 *buf;

  n = (unsigned)s_len(a->path);
  zx_strcpy(base, sizeof(base), a->path);
  base[n - 4] = 0;                        /* strip ".001" */
  zx_strcpy(a->temp, sizeof(a->temp), a->path);
  zx_strcat(a->temp, sizeof(a->temp), ".joined");
  if (!zx_open_new(&out, a->temp)) return 0;
  buf = (U8 *)zx_alloc(1 << 16);
  if (!buf) { zx_close(&out); return 0; }
  for (part = 1; part < 1000; part++) {
    char name[Z7X_PATH_MAX];
    char num[8];
    U32 got;
    zx_strcpy(name, sizeof(name), base);
    zx_strcat(name, sizeof(name), ".");
    num[0] = (char)('0' + (part / 100) % 10);
    num[1] = (char)('0' + (part / 10) % 10);
    num[2] = (char)('0' + part % 10);
    num[3] = 0;
    zx_strcat(name, sizeof(name), num);
    if (!zx_open_read(&in, name)) break;
    for (;;) {
      got = zx_read(&in, buf, 1 << 16);
      if (!got) break;
      if (!zx_write(&out, buf, got)) { zx_close(&in); zx_free(buf); zx_close(&out); return 0; }
    }
    zx_close(&in);
  }
  zx_free(buf);
  zx_close(&out);
  return part > 1;
}

/* --------------------------------------------------------------- single stream */
static void single_name_from(XArc *a)
{
  const char *base = zx_path_base(a->path);
  char tmp[Z7X_PATH_MAX];
  size_t n;

  zx_strcpy(tmp, sizeof(tmp), base);
  n = s_len(tmp);
  /* strip the compression extension: x.gz -> x, x.tgz -> x.tar */
  if (ext_is(tmp, ".tgz")) { tmp[n - 4] = 0; zx_strcat(tmp, sizeof(tmp), ".tar"); }
  else if (ext_is(tmp, ".tbz2") || ext_is(tmp, ".tbz")) {
    tmp[n - 4 > 0 ? n - 4 : 0] = 0;
    zx_strcat(tmp, sizeof(tmp), ".tar");
  }
  else if (ext_is(tmp, ".txz") || ext_is(tmp, ".tzst")) {
    tmp[n - 4] = 0;
    zx_strcat(tmp, sizeof(tmp), ".tar");
  }
  else {
    static const char *const drop[] = { ".bzip2", ".lzma", ".bz2", ".gzip",
                                        ".gz", ".xz", ".zst", ".z" };
    unsigned i;
    for (i = 0; i < sizeof(drop) / sizeof(drop[0]); i++) {
      size_t dl = s_len(drop[i]);
      if (n > dl && ext_is(tmp, drop[i])) { tmp[n - dl] = 0; break; }
    }
  }
  zx_strcpy(a->inner_name, sizeof(a->inner_name), tmp[0] ? tmp : "data");
}

static int single_decode(XArc *a, XSink *sink)
{
  U64 out = 0;
  int rc;
  if (!zx_seek(&a->f, a->data_off)) return 2;
  if (a->fmt == XF_ZSTD) rc = xf_zstd_decode(a, sink, &out);
  else if (a->fmt == XF_ZCMP) rc = xf_zcmp_extract(a, sink, 0);
  else if (a->fmt == XF_GZ) rc = gz_decode(a, &a->f, a->data_off, sink, &out);
  else if (a->fmt == XF_XZ) rc = xz_decode(a, &a->f, a->data_off, sink, &out);
  else rc = lzma_decode(a, &a->f, a->data_off, sink, &out);
  if (rc == 0 && a->n) a->ent[0].size = out;
  return rc;
}


int xf_stream_copy(XArc *a, U64 off, U64 n, XSink *sink)
{
  U8 *buf = (U8 *)zx_alloc(1 << 16);
  ZxFile *f = xf_file(a);
  int ok = 1;
  if (!buf) return 0;
  if (!zx_seek(f, off)) ok = 0;
  while (ok && n) {
    U32 want = (U32)(n > (1 << 16) ? (1 << 16) : n);
    U32 got = zx_read(f, buf, want);
    if (!got) { ok = 0; break; }
    if (sink && sink->write && !sink->write(sink->h, buf, got)) { ok = 0; break; }
    n -= got;
  }
  zx_free(buf);
  return ok;
}

int xf_file_sink_write(void *h, const void *data, size_t n)
{
  return zx_write((ZxFile *)h, data, (U32)n);
}

/* --------------------------------------------------------------- open / close */
XArc *xf_open(const char *path, const char *password)
{
  XArc *a = (XArc *)zx_zalloc(sizeof(XArc));
  int fmt;

  if (!a) return NULL;
  zx_strcpy(a->path, sizeof(a->path), path);
  if (password) zx_strcpy(a->pw, sizeof(a->pw), password);
  fmt = xf_format_of(path);
  a->fmt = fmt;

  if (fmt == XF_SPLIT) {
    if (!join_parts(a)) { xf_set_error(a, "cannot join the split volumes"); fmt = XF_NONE; }
    else {
      int inner = sniff(a->temp);
      if (inner == XF_NONE) { xf_set_error(a, "the joined volumes are a 7z archive; open the .001 with the 7z engine"); }
      else a->fmt = fmt = inner;
      zx_strcpy(a->path, sizeof(a->path), a->temp);
    }
  }
  if (fmt == XF_NONE) {
    if (!a->err[0]) xf_set_error(a, "unsupported container");
    return a;
  }
  if (!zx_open_read(&a->f, a->path)) {
    xf_set_error(a, "cannot open the file");
    return a;
  }
  a->f_open = 1;
  a->size = zx_size(&a->f);

  switch (fmt) {
    case XF_ZIP: if (xf_zip_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad zip directory"); } break;
    case XF_TAR: if (xf_tar_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad tar header"); } break;
    case XF_ISO: if (xf_iso_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad ISO9660 image"); } break;
    case XF_CAB: if (xf_cab_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad cabinet"); } break;
    case XF_RAR: if (xf_rar_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad RAR archive"); } break;
    case XF_LZH: if (xf_lzh_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad LHA archive"); } break;
    case XF_AR: if (xf_ar_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad ar archive"); } break;
    case XF_CPIO: if (xf_cpio_open(a) != 0) { if (!a->err[0]) xf_set_error(a, "bad cpio archive"); } break;
    case XF_GZ:
    case XF_BZ2:
    case XF_XZ:
    case XF_ZSTD:
    case XF_ZCMP:
    case XF_LZMA:
    default:
      a->data_off = 0;
      single_name_from(a);
      xf_add_entry(a, a->inner_name, 0, a->size, 0, 0, 0x20, 0, 0);
      break;
  }
  return a;
}

int   xf_count(XArc *a) { return a ? (int)a->n : 0; }
int   xf_format(XArc *a) { return a ? a->fmt : XF_NONE; }
const char *xf_error(XArc *a) { return a ? a->err : "no archive"; }

const XEntry *xf_entry(XArc *a, unsigned i)
{
  if (!a || i >= a->n) return NULL;
  return &a->ent[i];
}

void xf_close(XArc *a)
{
  if (!a) return;
  if (a->f_open) { zx_close(&a->f); a->f_open = 0; }
  if (a->ent) { zx_free(a->ent); a->ent = NULL; }
  if (a->aux) { zx_free(a->aux); a->aux = NULL; }
  if (a->temp[0]) zx_unlink(a->temp);
  zx_free(a);
}

/* ------------------------------------------------------------------ extract */
/* a .tar.gz / .tar.bz2 / .tar.xz is two layers: unwrap the outer stream into a
 * temp .tar, then let the tar backend walk it */
static XArc *unwrap_to_tar(XArc *a)
{
  XArc *inner;
  XSink plain;
  ZxFile *tf;
  int rc;

  zx_strcpy(a->temp, sizeof(a->temp), a->path);
  zx_strcat(a->temp, sizeof(a->temp), ".xfmt-tmp.tar");
  tf = (ZxFile *)zx_alloc(sizeof(ZxFile));
  if (!tf) return NULL;
  if (!zx_open_new(tf, a->temp)) { zx_free(tf); return NULL; }
  zx_memset(&plain, 0, sizeof(plain));
  plain.h = tf;
  plain.write = xf_file_sink_write;
  if (a->fmt == XF_ZSTD) rc = xf_zstd_decode(a, &plain, NULL);
  else if (a->fmt == XF_GZ) rc = gz_decode(a, &a->f, a->data_off, &plain, NULL);
  else if (a->fmt == XF_XZ) rc = xz_decode(a, &a->f, a->data_off, &plain, NULL);
  else if (a->fmt == XF_BZ2) rc = xf_bz2_extract(a, &plain, 0);
  else rc = lzma_decode(a, &a->f, a->data_off, &plain, NULL);
  zx_close(tf);
  zx_free(tf);
  if (rc != 0) { zx_unlink(a->temp); return NULL; }

  inner = (XArc *)zx_zalloc(sizeof(XArc));
  if (!inner) { zx_unlink(a->temp); return NULL; }
  zx_strcpy(inner->path, sizeof(inner->path), a->temp);
  inner->fmt = XF_TAR;
  if (!zx_open_read(&inner->f, inner->path)) { zx_free(inner); return NULL; }
  inner->f_open = 1;
  inner->size = zx_size(&inner->f);
  if (xf_tar_open(inner) != 0) { xf_close(inner); return NULL; }
  return inner;
}

int xf_extract(XArc *a, XSink *sink, char **masks, unsigned n_masks)
{
  unsigned i;
  int rc = 0;

  if (!a) return 2;
  if (a->err[0] && !a->n) return 2;
  if (sink) sink->owner = a;

  /* tar.gz & friends */
  if ((a->fmt == XF_GZ || a->fmt == XF_BZ2 || a->fmt == XF_XZ || a->fmt == XF_ZSTD) &&
      a->n == 1 && s_len(a->inner_name) > 4 &&
      zx_streq_no_case((const char *)a->inner_name + s_len(a->inner_name) - 4, ".tar")) {
    XArc *inner = unwrap_to_tar(a);
    if (!inner) { xf_set_error(a, "cannot unwrap the compressed tar"); return 2; }
    rc = xf_extract(inner, sink, masks, n_masks);
    xf_close(inner);
    return rc;
  }

  /* formats whose folders hold several files must be decoded in one pass */
  if (a->fmt == XF_CAB) return xf_cab_extract_all(a, sink, masks, n_masks);
  if (a->fmt == XF_RAR) {
    U8 m[8];
    if (zx_seek(xf_file(a), 0) && zx_read(xf_file(a), m, 8) == 8 &&
        m[6] == 0x01 && m[7] == 0x00)
      return xf_rar5_extract_all(a, sink, masks, n_masks);
    return xf_rar_extract_all(a, sink, masks, n_masks);
  }

  for (i = 0; i < a->n; i++) {
    const XEntry *e = &a->ent[i];
    int r;

    if (!xf_mask_hit(e->name, masks, n_masks)) continue;
    if (sink->open && !sink->open(sink->h, i, e->name, e->size, e->mtime))
      continue;
    switch (a->fmt) {
      case XF_ZIP:  r = xf_zip_extract(a, sink, i); break;
      case XF_TAR:  r = xf_tar_extract(a, sink, i); break;
      case XF_ISO:  r = xf_iso_extract(a, sink, i); break;
      case XF_BZ2:  r = xf_bz2_extract(a, sink, i); break;
      case XF_LZH:  r = xf_lzh_extract(a, sink, i); break;
      case XF_AR:   r = xf_ar_extract(a, sink, i); break;
      case XF_CPIO: r = xf_cpio_extract(a, sink, i); break;
      default:      r = single_decode(a, sink); break;
    }
    if (sink->close) sink->close(sink->h, r == 0);
    if (r != 0) return r;
  }
  return rc;
}
