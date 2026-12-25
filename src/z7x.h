/* z7x.h -- portable core declarations for 7zx (7-Zip engine, Win9x .. Win11)
 *
 * The whole program is written against this thin platform layer, so the same
 * archive engine compiles for:
 *   - Windows 95/98/ME/NT4/2000/XP/Vista/7/8/10/11  (src/os/plat_win.c, no CRT)
 *   - Linux/POSIX                                   (src/os/plat_posix.c, for tests)
 *
 * Only ANSI (ACP) path/console APIs are used: Unicode APIs do not exist on
 * Windows 95, so no code path may depend on them.
 */
#ifndef Z7X_H
#define Z7X_H

#include <stddef.h>

typedef unsigned char      U8;
typedef unsigned short     U16;
typedef unsigned int       U32;
typedef unsigned long long U64;
typedef int                Bool;

/* 260 is the Win9x / ANSI limit; raised so that deep trees work on NT class
 * systems through the \\?\ prefix (see src/os/plat_win.c). */
#define Z7X_PATH_MAX 1024

/* path separator used when building local file names */
#ifdef Z7X_NATIVE_FWD
  #define Z7X_SEP_CH '/'
  /* '/' only introduces a switch on the Windows build; on POSIX it is a path */
  #define Z7X_SLASH_IS_SWITCH 0
#else
  #define Z7X_SEP_CH '\\'
  #define Z7X_SLASH_IS_SWITCH 1
#endif

/* ------------------------------------------------------------------ memory */
void *zx_alloc(size_t n);
void *zx_zalloc(size_t n);
void  zx_free(void *p);
void *zx_memcpy(void *dst, const void *src, size_t n);
void *zx_memmove(void *dst, const void *src, size_t n);
void *zx_memset(void *dst, int c, size_t n);
int   zx_memcmp(const void *a, const void *b, size_t n);

/* ----------------------------------------------------------------- console */
void zx_out(const char *s, size_t n);
void zx_outs(const char *s);
void zx_outi(U64 v);            /* unsigned decimal */
void zx_outpad(U64 v, int width);/* right aligned decimal */
void zx_outhex(U32 v, int digits);
void zx_outsize(U64 v);         /* right aligned, 7-Zip like size column */
void zx_flush(void);
/* the GUI build redirects console output into a log window */
void zx_set_output_sink(void (*fn)(const char *p, size_t n));
void *zx_output_sink(void);            /* returns the current sink pointer */

/* progress / cancel hooks used by the GUI front end (no-ops when unset) */
void zx_set_progress(void (*fn)(const char *item, unsigned done, unsigned total));
void zx_set_cancel(int (*fn)(void));
void zx_progress(const char *item, unsigned done, unsigned total);
int  zx_cancelled(void);

/* ------------------------------------------------------------------- files */
typedef struct { void *h; } ZxFile;

int  zx_open_read(ZxFile *f, const char *path);
int  zx_open_new(ZxFile *f, const char *path);     /* create or truncate */
int  zx_open_append(ZxFile *f, const char *path);  /* keep contents, write at end */
U32  zx_read(ZxFile *f, void *buf, U32 len);       /* bytes actually read */
int  zx_write(ZxFile *f, const void *buf, U32 len);/* 1 ok, 0 error */
int  zx_seek(ZxFile *f, U64 pos);
U64  zx_tell(ZxFile *f);
U64  zx_size(ZxFile *f);
void zx_close(ZxFile *f);
int  zx_exists(const char *path);
int  zx_unlink(const char *path);
int  zx_rmdir(const char *path);
int  zx_rename(const char *from, const char *to);
U32  zx_read_stdin(void *buf, U32 len);   /* -si: read raw bytes from stdin */
int  zx_os_is_win9x(void);               /* 1 on 95/98/ME (no Unicode thread APIs) */

/* --------------------------------------------------------------- directory */
typedef struct {
  void *h;
  char  name[Z7X_PATH_MAX];   /* file name only */
  U64   size;
  U32   attrib;
  U64   mtime;                /* 100ns ticks since 1601 (FILETIME) */
} ZxDirIter;

int  zx_dir_open(ZxDirIter *it, const char *dir);  /* "" or "." -> current */
int  zx_dir_next(ZxDirIter *it);                   /* 1 entry, 0 end, -1 err */
void zx_dir_close(ZxDirIter *it);

int  zx_stat(const char *path, U64 *size, U32 *attrib, U64 *mtime,
             Bool *is_dir);

int  zx_mkdir(const char *path);
int  zx_set_mtime(const char *path, U64 ft);
int  zx_set_attrib(const char *path, U32 attr);
int  zx_mkdir_all(const char *path);          /* create missing parents */
int  zx_rmdir_tree(const char *path);         /* recursive delete */
int  zx_copy_file(const char *src, const char *dst, U64 mtime, U32 attrib);
U64  zx_now_ft(void);
void zx_ft_to_parts(U64 ft, U32 *y, U32 *mo, U32 *d,
                    U32 *hh, U32 *mi, U32 *ss);

/* --------------------------------------------------------------- character */
/* ANSI(ACP) -> UTF-16LE byte image, returns byte length incl. terminator */
unsigned zx_ansi_to_utf16(const char *src, U8 *dst, unsigned cap);
/* UTF-16LE byte image -> ANSI(ACP), returns byte length incl. terminator */
unsigned zx_utf16_to_ansi(const U8 *src, unsigned srcBytes,
                          char *dst, unsigned cap);

/* ------------------------------------------------------------------ buffer */
typedef struct { U8 *p; size_t len, cap; Bool oom; } ZxBuf;

void zx_buf_init(ZxBuf *b);
void zx_buf_free(ZxBuf *b);
Bool zx_buf_reserve(ZxBuf *b, size_t extra);
void zx_buf_add(ZxBuf *b, const void *data, size_t n);
void zx_buf_u8(ZxBuf *b, U32 v);
void zx_buf_u32(ZxBuf *b, U32 v);
void zx_buf_u64(ZxBuf *b, U64 v);
void zx_buf_num(ZxBuf *b, U64 v);       /* 7z variable length number */
void zx_buf_bits(ZxBuf *b, const U8 *flags, size_t nItems); /* 7z bit vector */
void zx_buf_patch_u32(ZxBuf *b, size_t at, U32 v);
void zx_buf_patch_u64(ZxBuf *b, size_t at, U64 v);

/* -------------------------------------------------------------------- crc */
void zx_crc_init(void);
U32  zx_crc32(U32 crc, const void *data, size_t n);

/* ------------------------------------------------------------------ string */
size_t zx_strlen(const char *s);
int    zx_streq(const char *a, const char *b);
int    zx_streq_no_case(const char *a, const char *b);
void   zx_strcpy(char *dst, size_t cap, const char *src);
void   zx_strcat(char *dst, size_t cap, const char *src);
char  *zx_strrchr(const char *s, int c);
int    zx_path_is_abs(const char *p);
void   zx_path_join(char *dst, size_t cap, const char *dir, const char *name);
void   zx_path_to_backslash(char *p);
int    zx_wild_match(const char *pat, const char *name);
int    zx_has_wildcard(const char *s);
void   zx_path_to_native(char *p);
void   zx_path_to_forward(char *p);
const char *zx_path_base(const char *p);
/* returns pointer to file extension including dot, or "" */
const char *zx_path_ext(const char *p);

/* --------------------------------------------------------------- items */
typedef struct {
  char disk[Z7X_PATH_MAX];  /* path usable for open() */
  char arc[Z7X_PATH_MAX];   /* name stored in archive, backslash separated */
  U64  size;
  U32  attrib;
  U64  mtime;
  U32  crc;                 /* filled while compressing / listing */
  Bool is_dir;
} ZxItem;

int  zx_item_add(ZxItem **arr, unsigned *count, unsigned *cap,
                 const char *disk, const char *arc, U64 size,
                 U32 attrib, U64 mtime, Bool is_dir);
void zx_items_sort(ZxItem *arr, unsigned count);

/* --------------------------------------------------------------- archive */
/* compression methods (the 7z "coder" at the end of a folder chain) */
enum {
  ZX_METHOD_AUTO = 0,
  ZX_METHOD_COPY,
  ZX_METHOD_LZMA,
  ZX_METHOD_LZMA2,
  ZX_METHOD_PPMD
};

/* pre-filters (the coder in front of the compressor) */
enum {
  ZX_FILTER_NONE = 0,
  ZX_FILTER_DELTA,
  ZX_FILTER_BCJ,      /* x86 branch converter */
  ZX_FILTER_ARM,
  ZX_FILTER_ARMT,
  ZX_FILTER_PPC,
  ZX_FILTER_SPARC,
  ZX_FILTER_IA64,
  ZX_FILTER_ARM64,
  ZX_FILTER_RISCV,    /* RISC-V branch converter (7-Zip 23+ method id) */
  ZX_FILTER_BCJ2      /* x86 CALL/JUMP split into four streams */
};

typedef struct {
  int  level;        /* -mx=0 .. -mx=9 */
  U64  dict_size;    /* 0 = derive from level */
  U32  fb;           /* -mfb, 0 = default */
  int  mc;           /* -mc, 0 = default */
  int  ppmd_order;   /* -mo, 0 = default (6) */
  U64  ppmd_mem;     /* PPMd model size, 0 = derive from dictionary */
  int  method;       /* ZX_METHOD_* */
  int  filter;       /* ZX_FILTER_* */
  unsigned delta_dist;   /* -m0=Delta:N */
  Bool method_set;   /* user forced the method */
  Bool filter_set;   /* user forced the filter */
  Bool solid;        /* -ms=on/off */
  Bool overwrite;    /* -y */
  Bool test_only;
  Bool recurse;      /* -r */
  Bool stream_out;   /* -so */
  Bool stream_in;    /* -si */
  char stream_in_name[Z7X_PATH_MAX]; /* -si[name], empty = "stdin" */
  U64  vol_size;     /* -v<size>: split the archive into volumes */
  unsigned mt_threads;  /* -mmt=N, 1 = single threaded (default) */
  Bool sfx;          /* -sfx: wrap the archive in 7zxsfs.exe */
  Bool delete_src;   /* -sdel */
  Bool slt;          /* -slt: machine readable listing */
  char **excl;       /* -x!mask */
  unsigned n_excl;
  char **incl;       /* -i!mask handled at collection time */
  unsigned n_incl;
  Bool password_set; /* -p: AES password supplied */
  Bool header_compress;  /* -mhc=on */
  Bool header_encrypt;   /* -mhe=on */
  Bool quiet;        /* internal: u/d/rn extract+rebuild, no chatter */
  Bool list_detail;  /* -ba? */
  int  verbose;      /* -bb */
  int  stdout_mode;  /* progress / listing detail */
} ZxOptions;

/* OLE drag out of archive entries (GUI build only), src/ui/dragout.c */
#ifdef _WIN32
int zx_ui_drag_files(void *hwnd, const char **files, unsigned n);
#endif

/* self extracting archives, src/sfx.c */
int zx_sfx_image_size(const char *path, U64 *out);
int zx_sfx_pack(const char *out_path, const char *arc_path);
#ifdef Z7X_SFX_BUILD
int zx_sfx_run(void);      /* stub mode: extract the appended archive */
#endif

/* create archive; returns 0 ok, 1 warning, 2 error */
int zx_archive_create(const char *arc_path, ZxItem *items, unsigned n_items,
                      const ZxOptions *opt);

/* list / test / extract; cmd: 'l', 't', 'x', 'e' */
int zx_archive_read(const char *arc_path, const char *out_dir, char cmd,
                    const ZxOptions *opt, char **masks, unsigned n_masks);

/* in-place style archive operations (u / d / rn), implemented by extract+rebuild */
int zx_archive_update(const char *arc, ZxItem *newItems, unsigned nItems,
                      ZxOptions *opt);
int zx_archive_delete(const char *arc, char **masks, unsigned n,
                      const ZxOptions *opt);
int zx_archive_rename(const char *arc, char **pairs, unsigned nPairs,
                      const ZxOptions *opt);

/* 7zAES (AES-256-CBC) decode support, src/aes7z.c */
void zx7z_set_password(const char *ansi);   /* UTF-8/ANSI -> UTF-16LE key input */
int  zx7z_have_password(void);
int  zx7z_aes_used(void);
int  zx7z_aes_decode(const U8 *props, unsigned propsSize, U8 *data, size_t size);

/* encoding side (used by create.c): props are built once per folder, then the
 * CBC state is fed 16-byte blocks in order. */
int   zx7z_aes_make_props(U8 *props, unsigned *propsSize);
void *zx7z_aes_enc_open(const U8 *props, unsigned propsSize);
void  zx7z_aes_enc_block(void *h, U8 *block);
void  zx7z_aes_enc_close(void *h);

/* one archive entry, as handed to the GUI list view */
typedef struct {
  char name[Z7X_PATH_MAX];
  U64  size;
  U64  packed;
  U64  mtime;
  U32  attrib;
  U32  crc;
  Bool is_dir;
  Bool has_crc;
  Bool has_packed;
} ZxEntry;

/* list every entry of an archive; caller frees *out with zx_free() */
int zx_archive_list(const char *arc_path, const ZxOptions *opt,
                    ZxEntry **out, unsigned *count);

/* CLI-compatible defaults; the GUI starts from these */
void zx_options_init(ZxOptions *opt);

/* collect a path (or wildcard) into an item list, like the CLI does */
int zx_cli_collect(const char *spec, ZxItem **arr, unsigned *n, unsigned *cap,
                   const ZxOptions *opt);

/* Explorer context menu integration (implemented per platform; the POSIX build
 * only reports that it does not apply) */
int zx_shell_reg(int unregister);

/* entry point shared by both platforms */
int zx_main(int argc, char **argv);
/* graphical front end (src/ui/winui.c), Win32 builds only */
int zx_ui_main(int argc, char **argv);

#endif /* Z7X_H */
