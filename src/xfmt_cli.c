/* xfmt_cli.c -- l / t / x / e for the non-7z containers (see src/xfmt.c)
 *
 * The command line front end calls xf_cli_run() before it hands anything to
 * the 7z engine; a return value of XF_CLI_NOT_MINE means "this is a 7z (or an
 * unknown) file, let the normal reader deal with it".
 */
#include "xfmt.h"


typedef struct {
  char outdir[Z7X_PATH_MAX];
  ZxFile f;
  int  f_open;
  int  to_stdout;
  int  test_only;
  U32  crc;
  int  crc_ok;
  const XEntry *e;
  XArc *arc;
  XSink *sink;
  unsigned done, total;
  int  errors;
} DiskSink;

/* zero padded unsigned decimal, used by the date/time column */
static void num_pad(U32 v, unsigned width)
{
  char b[12];
  unsigned n = 0;
  do { b[n++] = (char)('0' + (int)(v % 10)); v /= 10; } while (v && n < sizeof(b));
  while (n < width) b[n++] = '0';
  while (n) zx_out(&b[--n], 1);
}

/* strip drive specs, "..", absolute roots: nothing may escape outdir */
static void sanitize(const char *in, char *out, size_t cap)
{
  size_t k = 0;
  int last_sep = 0;
  while (*in && k + 1 < cap) {
    char c = *in++;
    if (c == '/' || c == '\\') {
      if (!last_sep && k) { out[k++] = Z7X_SEP_CH; last_sep = 1; }
      continue;
    }
    out[k++] = c;
    last_sep = 0;
  }
  while (k && (out[k - 1] == Z7X_SEP_CH)) k--;
  out[k] = 0;
  if (!k) zx_strcpy(out, cap, "unnamed");
  /* no ".." components */
  {
    char tmp[Z7X_PATH_MAX];
    size_t i = 0, o = 0;
    while (out[i]) {
      size_t j = i;
      while (out[j] && out[j] != Z7X_SEP_CH) j++;
      if (j - i == 2 && out[i] == '.' && out[i + 1] == '.') {
        /* drop it, and the separator that follows */
        i = j;
        if (out[i] == Z7X_SEP_CH) i++;
        continue;
      }
      if (o) tmp[o++] = Z7X_SEP_CH;
      while (i < j && o + 1 < sizeof(tmp)) tmp[o++] = out[i++];
      if (out[i] == Z7X_SEP_CH) i++;
    }
    tmp[o] = 0;
    zx_strcpy(out, cap, tmp[0] ? tmp : "unnamed");
  }
}

static void make_dirs_for(const char *full)
{
  char tmp[Z7X_PATH_MAX];
  size_t i;
  zx_strcpy(tmp, sizeof(tmp), full);
  for (i = 0; tmp[i]; i++) {
    if (tmp[i] == Z7X_SEP_CH && i > 0) {
      char save = tmp[i];
      tmp[i] = 0;
      zx_mkdir_all(tmp);
      tmp[i] = save;
    }
  }
}

static void unique_name(char *path, size_t cap)
{
  char base[Z7X_PATH_MAX];
  unsigned n = 1;
  size_t i, dot = 0;
  if (!zx_exists(path)) return;
  zx_strcpy(base, sizeof(base), path);
  for (i = 0; base[i]; i++) if (base[i] == '.') dot = i;
  for (;;) {
    char num[16];
    char tail[Z7X_PATH_MAX];
    unsigned k = 0, v = n;
    char rev[12];
    unsigned r = 0;
    while (v) { rev[r++] = (char)('0' + v % 10); v /= 10; }
    while (r) num[k++] = rev[--r];
    num[k] = 0;
    tail[0] = 0;
    if (dot) zx_strcpy(tail, sizeof(tail), base + dot);
    zx_strcpy(path, cap, base);
    if (dot) path[dot] = 0;
    zx_strcat(path, cap, "_");
    zx_strcat(path, cap, num);
    zx_strcat(path, cap, tail);
    if (!zx_exists(path)) return;
    n++;
  }
}

static int sink_open(void *h, unsigned idx, const char *name, U64 size, U64 mtime)
{
  DiskSink *d = (DiskSink *)h;
  const XEntry *e;
  if (d->sink && d->sink->owner) d->arc = (XArc *)d->sink->owner;
  e = xf_entry(d->arc, idx);
  char rel[Z7X_PATH_MAX], full[Z7X_PATH_MAX];

  d->e = e;
  d->crc = 0xFFFFFFFFu;
  d->crc_ok = 1;
  d->done = idx + 1;
  (void)size;
  if (d->test_only) { zx_progress(name, d->done, d->total); return 1; }
  if (!e || e->is_dir) {
    sanitize(name, rel, sizeof(rel));
    zx_path_join(full, sizeof(full), d->outdir, rel);
    zx_mkdir_all(full);
    return 1;
  }
  sanitize(name, rel, sizeof(rel));
  zx_path_join(full, sizeof(full), d->outdir, rel);
  make_dirs_for(full);
  if (!zx_streq(d->outdir, "-")) unique_name(full, sizeof(full));
  if (d->to_stdout) { d->f_open = 0; zx_progress(name, d->done, d->total); return 1; }
  if (!zx_open_new(&d->f, full)) {
    char msg[Z7X_PATH_MAX + 64];
    zx_strcpy(msg, sizeof(msg), "ERROR: cannot create ");
    zx_strcat(msg, sizeof(msg), full);
    zx_outs(msg);
    zx_outs("\n");
    d->errors++;
    return 0;
  }
  d->f_open = 1;
  zx_progress(name, d->done, d->total);
  if (mtime) zx_set_mtime(full, mtime);
  return 1;
}

static int sink_write(void *h, const void *data, size_t n)
{
  DiskSink *d = (DiskSink *)h;
  d->crc = zx_crc32(d->crc, data, n);
  if (d->test_only) return 1;
  if (d->to_stdout) { zx_out((const char *)data, n); return 1; }
  if (!d->f_open) return 0;
  return zx_write(&d->f, data, (U32)n);
}

static int sink_close(void *h, int ok)
{
  DiskSink *d = (DiskSink *)h;
  (void)ok;
  if (d->f_open) { zx_close(&d->f); d->f_open = 0; }
  if (d->test_only && d->e && d->e->has_crc) {
    U32 want = d->e->crc;
    if ((d->crc ^ 0xFFFFFFFFu) != want) {
      char msg[Z7X_PATH_MAX + 64];
      zx_strcpy(msg, sizeof(msg), "CRC Failed : ");
      zx_strcat(msg, sizeof(msg), d->e->name);
      zx_outs(msg);
      zx_outs("\n");
      d->crc_ok = 0;
      d->errors++;
    }
  }
  return 1;
}

static const char *fmt_of_entry(const XEntry *e)
{
  return e->is_dir ? "D" : ".";
}

int xf_cli_try(const char *arc, const char *outdir, char cmd,
               const ZxOptions *opt, char **masks, unsigned n_masks, int *code)
{
  XArc *a;
  DiskSink sink;
  XSink s;
  int rc;
  const char *label;

  if (!arc || cmd == 0) return 0;
  if (cmd != 'l' && cmd != 't' && cmd != 'x' && cmd != 'e') return 0;
  if (!xf_supported(arc)) return 0;
  /* 7z has its own path; a .7z never reaches this function */
  if (xf_format_of(arc) == XF_NONE) return 0;

  a = xf_open(arc, NULL);
  if (!a) return 0;
  if (xf_error(a)[0] && xf_count(a) == 0) {
    zx_outs("\nERROR: ");
    zx_outs(xf_error(a));
    zx_outs("\n");
    xf_close(a);
    *code = 2;
    return 1;
  }
  label = xf_format_name(xf_format(a));

  if (cmd == 'l') {
    unsigned i, n = (unsigned)xf_count(a);
    zx_outs("\nListing archive: ");
    zx_outs(arc);
    zx_outs("\nType = ");
    zx_outs(label);
    zx_outs("\n\n       Date   Time    Attr         Size   Name\n");
    zx_outs("-------------------  ----------  ------------------\n");
    for (i = 0; i < n; i++) {
      const XEntry *e = xf_entry(a, i);
      if (!e) continue;
      {
        U32 y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
        if (e->mtime) {
          zx_ft_to_parts(e->mtime, &y, &mo, &d, &hh, &mi, &ss);
          num_pad(y, 4); zx_outs("-"); num_pad(mo, 2); zx_outs("-");
          num_pad(d, 2); zx_outs(" "); num_pad(hh, 2); zx_outs(":");
          num_pad(mi, 2); zx_outs("  ");
        } else {
          zx_outs("                   ");
        }
      }
      zx_outsize(e->size);
      zx_outs("  ");
      zx_outs(e->is_dir ? "D.... " : "....A ");
      if (e->is_dir) {
        zx_outs(e->name);
        zx_outs(Z7X_SEP_CH == '\\' ? "\\" : "/");
      } else {
        zx_outs(e->name);
      }
      zx_outs("\n");
    }
    zx_outs("\n");
    xf_close(a);
    *code = 0;
    return 1;
  }

  zx_memset(&sink, 0, sizeof(sink));
  zx_strcpy(sink.outdir, sizeof(sink.outdir), outdir && outdir[0] ? outdir : ".");
  sink.to_stdout = (opt && opt->stream_out) ? 1 : 0;
  sink.test_only = (cmd == 't') ? 1 : 0;
  sink.arc = a;
  sink.total = (unsigned)xf_count(a);
  if (!sink.test_only && !sink.to_stdout) zx_mkdir_all(sink.outdir);
  zx_memset(&s, 0, sizeof(s));
  sink.sink = &s;
  s.h = &sink;
  s.open = sink_open;
  s.write = sink_write;
  s.close = sink_close;

  if (cmd == 't') {
    zx_outs("\nTesting archive: ");
    zx_outs(arc);
    zx_outs("\n");
  } else {
    zx_outs("\nExtracting archive: ");
    zx_outs(arc);
    zx_outs("\n");
  }
  rc = xf_extract(a, &s, masks, n_masks);
  if (sink.f_open) zx_close(&sink.f);
  if (rc != 0) {
    zx_outs("\nERROR: ");
    zx_outs(xf_error(a)[0] ? xf_error(a) : "cannot decode the stream");
    zx_outs("\n");
    xf_close(a);
    *code = 2;
    return 1;
  }
  if (sink.errors) {
    zx_outs("\nSome files failed\n");
    xf_close(a);
    *code = 2;
    return 1;
  }
  zx_outs("\nEverything is Ok\n\n");
  xf_close(a);
  *code = 0;
  return 1;
}

/* ------------------------------------------------------------- GUI helper */
int xf_ui_extract(const char *path, const char *outdir, char **masks,
                  unsigned n_masks)
{
  XArc *a;
  DiskSink sink;
  XSink s;
  int rc;

  if (!path || !outdir) return 2;
  a = xf_open(path, NULL);
  if (!a) return 2;
  if (xf_error(a)[0] && xf_count(a) == 0) { xf_close(a); return 2; }

  zx_memset(&sink, 0, sizeof(sink));
  zx_strcpy(sink.outdir, sizeof(sink.outdir), outdir);
  sink.arc = a;
  sink.total = (unsigned)xf_count(a);
  zx_mkdir_all(sink.outdir);
  zx_memset(&s, 0, sizeof(s));
  sink.sink = &s;
  s.h = &sink;
  s.open = sink_open;
  s.write = sink_write;
  s.close = sink_close;

  rc = xf_extract(a, &s, masks, n_masks);
  if (sink.f_open) zx_close(&sink.f);
  xf_close(a);
  return (rc == 0 && !sink.errors) ? 0 : 2;
}
