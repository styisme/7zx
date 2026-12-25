/* xfmt.h -- read-only support for archive formats other than 7z
 *
 * The 7z engine is the only thing 7zx can *write*; everything else here is
 * read-only (list / test / extract).  Each format is a small backend that
 * fills a shared entry table, so the CLI and the GUI do not care which
 * container they are looking at.
 */
#ifndef Z7X_XFMT_H
#define Z7X_XFMT_H

#include "z7x.h"

/* formats we can read (7z is handled by the main engine and never gets here) */
enum {
  XF_NONE = 0,
  XF_ZIP,
  XF_TAR,
  XF_GZ,
  XF_BZ2,
  XF_XZ,
  XF_LZMA,
  XF_ISO,
  XF_CAB,
  XF_ZSTD,
  XF_RAR,
  XF_LZH,
  XF_AR,
  XF_CPIO,
  XF_ZCMP,      /* .Z, Unix compress */
  XF_SPLIT      /* .001: the parts are concatenated first */
};

typedef struct XArc XArc;

/* what the size / name fields of a listing entry mean for single stream
 * formats: the whole stream is one entry */
typedef struct {
  char name[Z7X_PATH_MAX];   /* path inside the container, '\\' separated */
  U64  size;
  U64  packed;
  U64  mtime;                /* FILETIME ticks; 0 = unknown */
  U32  crc;
  U32  attrib;
  U8   is_dir;
  U8   has_crc;
} XEntry;

/* the per-entry writer handed to a backend: open a stream for entry #idx,
 * push bytes, close.  A NULL name means "skip this entry". */
typedef struct XSink {
  void *h;
  void *owner;               /* the XArc being extracted (set by xf_extract) */
  int (*open)(void *h, unsigned idx, const char *name, U64 size, U64 mtime);
  int (*write)(void *h, const void *data, size_t n);
  int (*close)(void *h, int ok);
} XSink;

/* probe: 1 when the file looks like something one of the backends can read */
int  xf_supported(const char *path);
/* container name for messages ("ZIP", "TAR", "gzip", ...) */
const char *xf_format_name(int fmt);
int  xf_format_of(const char *path);

/* open / list / extract / close */
XArc *xf_open(const char *path, const char *password);
int   xf_count(XArc *a);
const XEntry *xf_entry(XArc *a, unsigned i);
/* each entry in turn; masks are the same -x!/wildcards the CLI takes */
int   xf_extract(XArc *a, XSink *sink, char **masks, unsigned n_masks);
/* GUI entry point: unpack masks (NULL = everything) into outdir, quietly */
int   xf_ui_extract(const char *path, const char *outdir, char **masks,
                    unsigned n_masks);
void  xf_close(XArc *a);
const char *xf_error(XArc *a);
int   xf_format(XArc *a);

/* backends (each returns 0 on success) */
int xf_zip_open(XArc *a);
int xf_zip_extract(XArc *a, XSink *sink, unsigned idx);
int xf_tar_open(XArc *a);
int xf_tar_extract(XArc *a, XSink *sink, unsigned idx);
int xf_bz2_extract(XArc *a, XSink *sink, unsigned idx);
int xf_iso_open(XArc *a);
int xf_cab_open(XArc *a);
int xf_zstd_decode(XArc *a, XSink *sink, U64 *outp);
int xf_rar_open(XArc *a);
int xf_rar5_open(XArc *a);
int xf_lzh_open(XArc *a);
int xf_ar_open(XArc *a);
int xf_ar_extract(XArc *a, XSink *sink, unsigned idx);
int xf_lzh_extract(XArc *a, XSink *sink, unsigned idx);
int xf_cpio_open(XArc *a);
int xf_cpio_extract(XArc *a, XSink *sink, unsigned idx);
int xf_zcmp_extract(XArc *a, XSink *sink, unsigned idx);
/* the old LHA methods, src/fmt/lzh1.c */
int xf_lzh1_decode(const U8 *in, U32 inLen, U32 dictbits, XSink *sink, U64 usize);
int xf_lz5_decode(const U8 *in, U32 inLen, XSink *sink, U64 usize);
int xf_pm2_decode(const U8 *in, U32 inLen, XSink *sink, U64 usize);
int xf_lzs_decode(const U8 *in, U32 inLen, XSink *sink, U64 usize);
int xf_rar_extract_all(XArc *a, XSink *sink, char **masks, unsigned n_masks);
int xf_rar5_extract_all(XArc *a, XSink *sink, char **masks, unsigned n_masks);
int xf_cab_extract_all(XArc *a, XSink *sink, char **masks, unsigned n_masks);
int xf_iso_extract(XArc *a, XSink *sink, unsigned idx);
/* copy a byte range of the container out through the sink */
int xf_stream_copy(XArc *a, U64 off, U64 n, XSink *sink);
int xf_single_extract(XArc *a, XSink *sink, unsigned idx); /* gz/xz/lzma */

/* inflate (RFC1951) used by zip and gzip, src/fmt/inflate.c */
typedef int (*InfSink)(void *h, const U8 *data, size_t n);
/* returns 0 ok, 1 truncated, 2 bad data */
int zx_inflate_raw(ZxFile *f, InfSink s, void *h,
                   U64 *produced, U64 *consumed, const U8 *pre, size_t preLen);
/* the same inflate over a memory buffer, with a 32 KB preset dictionary
 * (MSZIP blocks inside a cabinet).  returns 0 ok, 1 truncated, 2 bad, 3 sink */
int zx_inflate_mem(const U8 *in, U32 inLen, InfSink s, void *h,
                   U64 *produced, U32 *used, const U8 *dict, U32 dictLen);

/* shared helpers for the backends */
void xf_set_error(XArc *a, const char *msg);
int  xf_add_entry(XArc *a, const char *name, U64 size, U64 packed, U64 mtime,
                  U32 crc, U32 attrib, int is_dir, int has_crc);
int  xf_mask_hit(const char *name, char **masks, unsigned n_masks);

/* internal accessors used by the backends */
ZxFile *xf_file(XArc *a);
void   *xf_aux(XArc *a);           /* backend private state */
U64     xf_arc_size(XArc *a);
void    xf_set_aux(XArc *a, void *p);
unsigned xf_arc_count(XArc *a);
const char *xf_password(XArc *a);
/* DOS date/time (zip, cab) -> FILETIME ticks */
U64     xf_dos_time(U32 dosdate, U32 dostime);

#endif
