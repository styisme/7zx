/* main.c -- 7zx command line front end
 *
 * Commands : a (add)  l (list)  t (test)  x (extract)  e (extract flat)
 *            u (update)  d (delete)  rn (rename)
 * Switches : -mx -md -mfb -mc -m0..-m2 -ms -mhc -mhe -mmt -o -y -r
 *            -x!mask -i!mask -p -so -sdel -slt -bb -t7z -w -scs @listfile
 *
 * Everything is plain ANSI C against the thin platform layer in z7x.h, so the
 * same file compiles into the Windows 95 PE and the Linux test binary.
 */
#include "z7x.h"
#include "version_gen.h"

#define MAX_SPECS 4096
#define MAX_MASKS 256

static const char *prog_name = "7zx";

static void banner(void)
{
  zx_outs("\n");
  zx_outs(prog_name);
  zx_outs(" ");
  zx_outs(Z7X_VERSION_STRING);
  zx_outs(" (x86) : 7-Zip engine for Windows 95 .. 11\n");
}

static void show_version(void)
{
  zx_outs("\n");
  zx_outs(prog_name);
  zx_outs(" ");
  zx_outs(Z7X_VERSION_STRING);
  zx_outs("  build ");
  zx_outi(Z7X_BUILD_NUMBER);
  zx_outs("  (");
  zx_outs(Z7X_BUILD_DATE);
  zx_outs(")\n");
  zx_outs("7-Zip compatible archiver: portable C core, no CRT, ANSI Win32 only.\n");
  zx_outs("Engine    : LZMA SDK ");
  zx_outs(Z7X_ENGINE_VERSION);
  zx_outs("  (7z container, LZMA/LZMA2/PPMd, BCJ/Delta, 7zAES-256 read)\n");
  zx_outs("Binary    : Win32 ANSI, PE subsystem 4.00, i386 code, imports from kernel32 only\n");
  zx_outs("Runs on   : Windows 95 / 98 / ME / NT4 / 2000 / XP / Vista / 7 / 8 / 10 / 11\n");
  zx_outs("Version   : injected at build time from the VERSION file\n");
  zx_outs("            (build/version_gen.py --set X.Y.Z --build N)\n");
}

static void show_help(void)
{
  zx_outs("\n7zx " Z7X_VERSION_STRING " - 7-Zip engine for Windows 95 .. 11\n\n");
  zx_outs("Usage: 7zx <command> <archive> [files...] [switches]\n\n");
  zx_outs("Commands\n");
  zx_outs("  a   add files to archive (create if missing)\n");
  zx_outs("  u   update archive: add new files, refresh changed ones\n");
  zx_outs("  d   delete entries from archive\n");
  zx_outs("  rn  rename entries:  rn a.7z old1 new1 [old2 new2 ...]\n");
  zx_outs("  l   list contents\n");
  zx_outs("  t   test integrity\n");
  zx_outs("  x   extract with full paths\n");
  zx_outs("  e   extract to one folder (no paths)\n");
  zx_outs("  reg / unreg  add / remove the Explorer right-click menu\n");
  zx_outs("\nSwitches\n");
  zx_outs("  -mx=0..9      compression level (default 5)\n");
  zx_outs("  -m0=<method>  first coder: Copy LZMA LZMA2 PPMd BCJ ARM ARMT PPC\n");
  zx_outs("                SPARC IA64 ARM64 RISCV Delta[:N]\n");
  zx_outs("  -m1=<method>  second coder (compressor after the filter)\n");
  zx_outs("  -md=size      dictionary: 64k 1m 16m 32m (default depends on -mx)\n");
  zx_outs("  -mfb=n -mc=n  LZMA fast-bytes / match-cycles\n");
  zx_outs("  -ms=on|off    solid blocks (default on)\n");
  zx_outs("  -mhc=on|off   compress the archive header (default off)\n");
  zx_outs("  -mhe=on       encrypt the archive header (needs -p)\n");
  zx_outs("  -mmt[=n]      worker threads for LZMA/LZMA2 (default 1)\n");
  zx_outs("  -o<dir>       output folder for x/e\n");
  zx_outs("  -y            assume Yes on all queries\n");
  zx_outs("  -r            recurse subdirectories\n");
  zx_outs("  -x!<mask>     exclude files   -i!<mask>  include only these\n");
  zx_outs("  -sdel         delete source files after a successful add\n");
  zx_outs("  -so           write extracted data to stdout\n");
  zx_outs("  -slt          machine readable listing\n");
  zx_outs("  -bb0..3       output verbosity\n");
  zx_outs("  -p[password]  password: decrypts, and encrypts when creating\n");
  zx_outs("  -t7z          archive type (only 7z)\n");
  zx_outs("  @file         read more file names from a list file\n");
  zx_outs("\nExamples\n");
  zx_outs("  7zx a backup.7z C:\\work\\*.txt -mx=9\n");
  zx_outs("  7zx a prog.7z prog -m0=BCJ -m1=LZMA2:d=16m\n");
  zx_outs("  7zx x backup.7z -oD:\\restore -y\n");
  zx_outs("  7zx l backup.7z -slt\n");
}

/* ------------------------------------------------------------------ util */
static int str_ci_eq(const char *a, const char *b) { return zx_streq_no_case(a, b); }

static U64 default_dict_for_level(int level)
{
  /* Win9x friendly: a 32 MB machine can still compress at -mx=0..3 */
  static const U32 k[10] = {
    64u * 1024, 64u * 1024, 64u * 1024, 64u * 1024, 512u * 1024,
    1024u * 1024, 4u * 1024 * 1024, 8u * 1024 * 1024,
    16u * 1024 * 1024, 32u * 1024 * 1024
  };
  if (level < 0) level = 0;
  if (level > 9) level = 9;
  return k[level];
}

static int parse_size(const char *s, U64 *out)
{
  U64 v = 0;
  int digits = 0;
  while (*s >= '0' && *s <= '9') { v = v * 10 + (U64)(*s - '0'); s++; digits++; }
  if (!digits) return 0;
  if (*s == 'k' || *s == 'K') { v <<= 10; s++; }
  else if (*s == 'm' || *s == 'M') { v <<= 20; s++; }
  else if (*s == 'g' || *s == 'G') { v <<= 30; s++; }
  else if (*s == 'b' || *s == 'B') { s++; }
  *out = v;
  return *s == 0;
}

/* one method token, e.g. "LZMA2", "LZMA2:d=16m", "Delta:4", "BCJ" */
static int parse_method_token(const char *tok, ZxOptions *opt)
{
  char name[16];
  unsigned n = 0;
  const char *p = tok;
  int filter = 0, method = 0;

  while (*p && *p != ':' && n + 1 < sizeof(name)) name[n++] = *p++;
  name[n] = 0;

  if (str_ci_eq(name, "copy")) method = ZX_METHOD_COPY;
  else if (str_ci_eq(name, "lzma")) method = ZX_METHOD_LZMA;
  else if (str_ci_eq(name, "lzma2")) method = ZX_METHOD_LZMA2;
  else if (str_ci_eq(name, "ppmd")) method = ZX_METHOD_PPMD;
  else if (str_ci_eq(name, "bcj")) filter = ZX_FILTER_BCJ;
  else if (str_ci_eq(name, "arm")) filter = ZX_FILTER_ARM;
  else if (str_ci_eq(name, "armt")) filter = ZX_FILTER_ARMT;
  else if (str_ci_eq(name, "ppc")) filter = ZX_FILTER_PPC;
  else if (str_ci_eq(name, "sparc")) filter = ZX_FILTER_SPARC;
  else if (str_ci_eq(name, "ia64")) filter = ZX_FILTER_IA64;
  else if (str_ci_eq(name, "arm64")) filter = ZX_FILTER_ARM64;
  else if (str_ci_eq(name, "riscv")) filter = ZX_FILTER_RISCV;
  else if (str_ci_eq(name, "delta")) filter = ZX_FILTER_DELTA;
  else if (str_ci_eq(name, "bcj2")) filter = ZX_FILTER_BCJ2; else {
    zx_outs("\nERROR: unknown method: ");
    zx_outs(tok);
    zx_outs("\n");
    return 0;
  }

  while (*p == ':') {
    char key[8];
    unsigned kn = 0;
    const char *v;
    p++;
    while (*p && *p != '=' && *p != ':' && kn + 1 < sizeof(key)) key[kn++] = *p++;
    key[kn] = 0;
    if (*p == '=') {
      p++;
      v = p;
      while (*p && *p != ':') p++;
    } else {
      v = key;      /* "-m0=Delta:4" writes the number as the whole token */
      if (kn && key[0] >= '0' && key[0] <= '9') {
        U64 sz = 0;
        if (parse_size(key, &sz)) {
          if (filter == ZX_FILTER_DELTA) opt->delta_dist = (unsigned)sz;
          else opt->fb = (U32)sz;
        }
        continue;
      }
      v = key;
    }
    {
      char val[16];
      unsigned vn = 0;
      while (v[vn] && v[vn] != ':' && vn + 1 < sizeof(val)) { val[vn] = v[vn]; vn++; }
      val[vn] = 0;
      if (str_ci_eq(key, "d")) {
        U64 sz = 0;
        if (!parse_size(val, &sz)) {
          zx_outs("\nERROR: bad method dictionary size\n");
          return 0;
        }
        opt->dict_size = sz;
      } else if (str_ci_eq(key, "fb")) {
        U64 sz = 0;
        if (parse_size(val, &sz)) opt->fb = (U32)sz;
      } else if (str_ci_eq(key, "o")) {
        U64 sz = 0;
        if (parse_size(val, &sz) && sz >= 2 && sz <= 64) opt->ppmd_order = (int)sz;
      } else if (str_ci_eq(key, "mem")) {
        U64 sz = 0;
        if (parse_size(val, &sz)) opt->ppmd_mem = sz;
      } else if (str_ci_eq(key, "mc")) {
        U64 sz = 0;
        if (parse_size(val, &sz)) opt->mc = (int)sz;
      }
    }
  }

  if (filter) {
    opt->filter = filter;
    opt->filter_set = 1;
    if (filter == ZX_FILTER_DELTA && !opt->delta_dist) opt->delta_dist = 4;
    return 1;
  }
  if (method) {
    opt->method = method;
    opt->method_set = 1;
    return 1;
  }
  return 0;
}

/* -m... switch; returns 0 on error */
static int parse_m_switch(const char *s, ZxOptions *opt)
{
  const char *p = s + 1;   /* skip 'm' */

  if (*p >= '0' && *p <= '9') {
    p++;
    if (*p == '=') p++;
    if (*p) return parse_method_token(p, opt);
    return 1;
  }
  if (p[0] == 'o' && p[1] == '=') {
    const char *v = p + 2;
    if (*v < '2' || *v > '9') { zx_outs("\nERROR: bad -mo value (2..9)\n"); return 0; }
    opt->ppmd_order = *v - '0';
    return 1;
  }
  if (p[0] == 'x') {
    const char *v = p + 1;
    if (*v == '=') v++;
    if (*v < '0' || *v > '9') { zx_outs("\nERROR: bad -mx value\n"); return 0; }
    opt->level = *v - '0';
    opt->dict_size = default_dict_for_level(opt->level);
    return 1;
  }
  if (p[0] == 'd') {
    U64 sz = 0;
    const char *v = p + 1;
    if (*v == '=') v++;
    if (!parse_size(v, &sz) || sz < 4096) { zx_outs("\nERROR: bad -md size\n"); return 0; }
    opt->dict_size = sz;
    return 1;
  }
  if (p[0] == 'f' && p[1] == 'b') {
    U64 sz = 0;
    const char *v = p + 2;
    if (*v == '=') v++;
    if (!parse_size(v, &sz)) { zx_outs("\nERROR: bad -mfb value\n"); return 0; }
    opt->fb = (U32)sz;
    return 1;
  }
  if (p[0] == 'c') {
    U64 sz = 0;
    const char *v = p + 1;
    if (*v == '=') v++;
    if (!parse_size(v, &sz)) { zx_outs("\nERROR: bad -mc value\n"); return 0; }
    opt->mc = (int)sz;
    return 1;
  }
  if (p[0] == 's') {
    const char *v = p + 1;
    if (*v == '=') v++;
    opt->solid = !(v[0] == 'o' && v[1] == 'f');
    return 1;
  }
  if (p[0] == 'h' && p[1] == 'c') {
    const char *v = p + 2;
    if (*v == '=') v++;
    opt->header_compress = (v[0] != 'o' || v[1] != 'f');
    return 1;
  }
  if (p[0] == 'h' && p[1] == 'e') {
    const char *v = p + 2;
    if (*v == '=') v++;
    opt->header_encrypt = (v[0] != 'o' || v[1] != 'f');
    return 1;
  }
  if (p[0] == 't' && p[1] == 'm') return 1;   /* -mtm */
  if (p[0] == 'm' && p[1] == 't') {            /* -mmt[N] */
    const char *v = p + 2;
    unsigned n = 0;
    if (*v == '=') v++;
    if (*v == 'o') v++;
    while (*v >= '0' && *v <= '9') { n = n * 10 + (unsigned)(*v - '0'); v++; }
    if (n == 0) n = 2;                         /* bare -mmt means two threads */
    if (n > 64) n = 64;
    opt->mt_threads = n;
    return 1;
  }
  return 1;
}

static int mask_list_hit(char **masks, unsigned n, const char *name)
{
  unsigned i;
  for (i = 0; i < n; i++) {
    if (zx_wild_match(masks[i], name)) return 1;
    if (zx_wild_match(masks[i], zx_path_base(name))) return 1;
  }
  return 0;
}

/* ------------------------------------------------ collecting input files */
/* -x! always wins; -i! keeps only matching files (directories are kept so the
 * tree structure survives, exactly like 7-Zip does) */
static int excluded_by_switch(const char *arcPath, Bool isDir,
                              const ZxOptions *opt)
{
  if (opt->n_excl && mask_list_hit(opt->excl, opt->n_excl, arcPath)) return 1;
  if (!isDir && opt->n_incl && !mask_list_hit(opt->incl, opt->n_incl, arcPath))
    return 1;
  return 0;
}

static int collect_path(ZxItem **arr, unsigned *n, unsigned *cap,
                        const char *diskPath, const char *arcPath, int depth,
                        const ZxOptions *opt)
{
  U64 size = 0, mtime = 0;
  U32 attrib = 0;
  Bool isDir = 0;

  if (depth > 64) {
    zx_outs("WARNING: nesting too deep, skipped: ");
    zx_outs(diskPath);
    zx_outs("\n");
    return 1;
  }
  if (!zx_stat(diskPath, &size, &attrib, &mtime, &isDir)) {
    zx_outs("\nERROR: cannot open file or directory: ");
    zx_outs(diskPath);
    zx_outs("\n");
    return 0;
  }
  if (excluded_by_switch(arcPath, isDir, opt)) return 1;
  if (!zx_item_add(arr, n, cap, diskPath, arcPath, isDir ? 0 : size,
                   attrib, mtime, isDir))
    return 0;
  if (isDir) {
    ZxDirIter it;
    if (!zx_dir_open(&it, diskPath)) {
      zx_outs("\nERROR: cannot enumerate directory: ");
      zx_outs(diskPath);
      zx_outs("\n");
      return 0;
    }
    for (;;) {
      int r = zx_dir_next(&it);
      char childDisk[Z7X_PATH_MAX], childArc[Z7X_PATH_MAX];
      if (r == 0) break;
      if (r < 0) { zx_dir_close(&it); return 0; }
      zx_path_join(childDisk, sizeof(childDisk), diskPath, it.name);
      zx_path_join(childArc, sizeof(childArc), arcPath, it.name);
      zx_path_to_backslash(childArc);
      if (!collect_path(arr, n, cap, childDisk, childArc, depth + 1, opt)) {
        zx_dir_close(&it);
        return 0;
      }
    }
    zx_dir_close(&it);
  }
  return 1;
}

static void arc_name_from_spec(const char *spec, char *out, size_t cap)
{
  char tmp[Z7X_PATH_MAX];
  size_t n;
  zx_strcpy(tmp, sizeof(tmp), spec);
  n = zx_strlen(tmp);
  while (n > 1 && (tmp[n - 1] == '\\' || tmp[n - 1] == '/')) tmp[--n] = 0;
  zx_strcpy(out, cap, zx_path_base(tmp));
  if (!out[0]) zx_strcpy(out, cap, "archive");
}

static void split_mask(const char *spec, char *dir, size_t dirCap,
                       char *mask, size_t maskCap)
{
  size_t i, cut = (size_t)-1;
  for (i = 0; spec[i]; i++)
    if (spec[i] == '\\' || spec[i] == '/') cut = i;
  if (cut == (size_t)-1) {
    zx_strcpy(dir, dirCap, "");
    zx_strcpy(mask, maskCap, spec);
  } else {
    size_t n = cut ? cut : 1;
    if (n >= dirCap) n = dirCap - 1;
    zx_memcpy(dir, spec, n);
    dir[n] = 0;
    zx_strcpy(mask, maskCap, spec + cut + 1);
  }
}

static int collect_spec(ZxItem **arr, unsigned *n, unsigned *cap,
                        const char *spec, const ZxOptions *opt)
{
  char dir[Z7X_PATH_MAX], mask[Z7X_PATH_MAX], arcName[Z7X_PATH_MAX];
  char arcPrefix[Z7X_PATH_MAX];
  char full[Z7X_PATH_MAX];
  ZxDirIter it;
  const char *scanDir;
  unsigned before = *n;
  int r;

  if (!zx_has_wildcard(spec)) {
    zx_strcpy(full, sizeof(full), spec);
    arc_name_from_spec(spec, arcName, sizeof(arcName));
    return collect_path(arr, n, cap, full, arcName, 0, opt);
  }

  split_mask(spec, dir, sizeof(dir), mask, sizeof(mask));
  zx_strcpy(arcPrefix, sizeof(arcPrefix), dir);
  zx_path_to_backslash(arcPrefix);
  while (arcPrefix[0] && arcPrefix[zx_strlen(arcPrefix) - 1] == '\\')
    arcPrefix[zx_strlen(arcPrefix) - 1] = 0;
  if (zx_streq(arcPrefix, ".") || zx_streq(arcPrefix, ".\\")) arcPrefix[0] = 0;
  scanDir = dir[0] ? dir : ".";
  if (!zx_dir_open(&it, scanDir)) {
    zx_outs("\nERROR: cannot enumerate directory: ");
    zx_outs(scanDir);
    zx_outs("\n");
    return 0;
  }
  for (;;) {
    char childDisk[Z7X_PATH_MAX], childArc[Z7X_PATH_MAX];
    r = zx_dir_next(&it);
    if (r == 0) break;
    if (r < 0) { zx_dir_close(&it); return 0; }
    if (it.name[0] == '.' && (!it.name[1] || (it.name[1] == '.' && !it.name[2]))) continue;
    if (!zx_wild_match(mask, it.name)) continue;
    if (dir[0]) zx_path_join(childDisk, sizeof(childDisk), dir, it.name);
    else zx_strcpy(childDisk, sizeof(childDisk), it.name);
    if (arcPrefix[0]) zx_path_join(childArc, sizeof(childArc), arcPrefix, it.name);
    else zx_strcpy(childArc, sizeof(childArc), it.name);
    zx_path_to_backslash(childArc);
    if (!collect_path(arr, n, cap, childDisk, childArc, 0, opt)) {
      zx_dir_close(&it);
      return 0;
    }
  }
  zx_dir_close(&it);
  if (*n == before) {
    zx_outs("WARNING: no files matched: ");
    zx_outs(spec);
    zx_outs("\n");
  }
  return 1;
}

/* @listfile support: one spec per line */
static int read_list_file(const char *path, char **specs, unsigned *nSpecs)
{
  ZxFile f;
  char line[Z7X_PATH_MAX];
  unsigned len = 0;
  int ok = 1;

  if (!zx_open_read(&f, path)) {
    zx_outs("\nERROR: cannot open list file: ");
    zx_outs(path);
    zx_outs("\n");
    return 0;
  }
  for (;;) {
    U8 ch;
    U32 got = zx_read(&f, &ch, 1);
    if (got == 0 || ch == '\n' || ch == '\r') {
      if (len) {
        char *copy = (char *)zx_alloc(len + 1);
        if (copy && *nSpecs < MAX_SPECS) {
          zx_memcpy(copy, line, len);
          copy[len] = 0;
          specs[(*nSpecs)++] = copy;
        } else ok = 0;
        len = 0;
      }
      if (got == 0) break;
      continue;
    }
    if (len + 1 < sizeof(line)) line[len++] = (char)ch;
  }
  zx_close(&f);
  return ok;
}

/* ------------------------------------------------- GUI facing entry points */
void zx_options_init(ZxOptions *opt)
{
  zx_memset(opt, 0, sizeof(*opt));
  opt->level = 5;
  opt->dict_size = default_dict_for_level(5);
  opt->method = ZX_METHOD_LZMA2;
  opt->filter = ZX_FILTER_NONE;
  opt->solid = 1;
}

int zx_cli_collect(const char *spec, ZxItem **arr, unsigned *n, unsigned *cap,
                   const ZxOptions *opt)
{
  return collect_spec(arr, n, cap, spec, opt);
}

/* -------------------------------------------------------------------- main */
int zx_main(int argc, char **argv)
{
  const char *cmd;
  const char *archive = NULL;
  char *specs[MAX_SPECS];
  unsigned nSpecs = 0;
  char outDir[Z7X_PATH_MAX];
  char *excl[MAX_MASKS];
  char *incl[MAX_MASKS];
  unsigned nExcl = 0, nIncl = 0;
  ZxOptions opt;
  int i;
  int cmdIsAdd, cmdIsUpdate, cmdIsDelete, cmdIsRename, cmdIsRead;

#ifdef Z7X_SFX_BUILD
  /* 7zxsfs.exe: no arguments, just unpack the archive appended to ourselves */
  (void)argc; (void)argv;
  zx_crc_init();
  return zx_sfx_run();
#endif

  zx_crc_init();

  zx_memset(&opt, 0, sizeof(opt));
  opt.level = 5;
  opt.dict_size = default_dict_for_level(5);
  opt.method = ZX_METHOD_LZMA2;      /* 7-Zip 23 default for .7z */
  opt.filter = ZX_FILTER_NONE;
  opt.solid = 1;
  outDir[0] = 0;

  if (argc < 2) { show_help(); return 1; }

  cmd = argv[1];
  if (str_ci_eq(cmd, "-version") || str_ci_eq(cmd, "--version") ||
      str_ci_eq(cmd, "i") || str_ci_eq(cmd, "-i")) {
    show_version();
    return 0;
  }
  if (str_ci_eq(cmd, "-h") || str_ci_eq(cmd, "--help") || str_ci_eq(cmd, "-?") ||
      str_ci_eq(cmd, "/?") || str_ci_eq(cmd, "h")) {
    show_help();
    return 0;
  }

  if (str_ci_eq(cmd, "reg")) return zx_shell_reg(0);
  if (str_ci_eq(cmd, "unreg")) return zx_shell_reg(1);

  cmdIsAdd = str_ci_eq(cmd, "a");
  cmdIsUpdate = str_ci_eq(cmd, "u");
  cmdIsDelete = str_ci_eq(cmd, "d");
  cmdIsRename = str_ci_eq(cmd, "rn");
  cmdIsRead = (zx_strlen(cmd) == 1 &&
               (cmd[0] == 'l' || cmd[0] == 't' || cmd[0] == 'x' || cmd[0] == 'e'));

  if (!cmdIsAdd && !cmdIsUpdate && !cmdIsDelete && !cmdIsRename && !cmdIsRead) {
    zx_outs("\nERROR: unknown command: ");
    zx_outs(cmd);
    zx_outs("\nType 7zx with no parameters for help.\n");
    return 2;
  }

  for (i = 2; i < argc; i++) {
    const char *a = argv[i];
    if (a[0] == '-' || (Z7X_SLASH_IS_SWITCH && a[0] == '/')) {
      const char *s = a + 1;
      if (str_ci_eq(s, "version")) { show_version(); return 0; }
      if (str_ci_eq(s, "y") || str_ci_eq(s, "yes")) { opt.overwrite = 1; continue; }
      if (str_ci_eq(s, "r") || str_ci_eq(s, "r-") || str_ci_eq(s, "r0")) {
        opt.recurse = (s[1] != '-');
        continue;
      }
      if (str_ci_eq(s, "so")) { opt.stream_out = 1; continue; }
      if (s[0] == 's' && s[1] == 'i' && (s[2] == 0 || s[2] == '=')) {
        /* -si or -si[name]: archive a single stream read from stdin */
        const char *v = s + 2;
        if (*v == '=') v++;
        if (*v) zx_strcpy(opt.stream_in_name, sizeof(opt.stream_in_name), v);
        opt.stream_in = 1;
        continue;
      }
      if (str_ci_eq(s, "sfx")) { opt.sfx = 1; continue; }
      if (str_ci_eq(s, "sdel")) { opt.delete_src = 1; continue; }
      if (str_ci_eq(s, "slt")) { opt.slt = 1; continue; }
      if (str_ci_eq(s, "ssw")) continue;
      if (str_ci_eq(s, "ba")) { opt.list_detail = 1; continue; }
      if (str_ci_eq(s, "bd")) continue;
      if (s[0] == 'b' && s[1] == 'b') {
        opt.verbose = (s[2] >= '0' && s[2] <= '9') ? s[2] - '0' : 1;
        continue;
      }
      if (s[0] == 'm') {
        if (!parse_m_switch(s, &opt)) return 2;
        continue;
      }
      if (s[0] == 'x' || s[0] == 'i') {
        const char *v = s + 1;
        int is_excl = (s[0] == 'x');
        if (*v == 'r' || *v == 'R') v++;
        if (*v == '!') v++;
        if (!*v) { zx_outs("\nERROR: empty mask after -x/-i\n"); return 2; }
        if (is_excl) {
          if (nExcl < MAX_MASKS) excl[nExcl++] = (char *)v;
        } else {
          if (nIncl < MAX_MASKS) incl[nIncl++] = (char *)v;
        }
        continue;
      }
      if (s[0] == 'o') {
        const char *v = s + 1;
        if (*v == '=') v++;
        zx_strcpy(outDir, sizeof(outDir), v);
        continue;
      }
      if (s[0] == 'p') {
        const char *v = s + 1;
        if (*v == '=') v++;
        if (!*v) {
          zx_outs("\nERROR: -p needs a password on the command line (-pSECRET)\n");
          return 2;
        }
        zx7z_set_password(v);
        opt.password_set = 1;
        continue;
      }
      if (s[0] == 'v') {
        /* -v<size>[b|k|m|g] */
        const char *v = s + 1;
        U64 val = 0, mult = 1;
        int any = 0;
        if (*v == '=') v++;
        while (*v >= '0' && *v <= '9') { val = val * 10 + (U64)(*v - '0'); v++; any = 1; }
        if (*v == 'k' || *v == 'K') { mult = 1024; v++; }
        else if (*v == 'm' || *v == 'M') { mult = 1024 * 1024; v++; }
        else if (*v == 'g' || *v == 'G') { mult = (U64)1024 * 1024 * 1024; v++; }
        else if (*v == 'b' || *v == 'B') { v++; }
        if (!any || *v || val == 0) {
          zx_outs("\nERROR: bad volume size, use -v<size> with b/k/m/g suffix (-v10m)\n");
          return 2;
        }
        opt.vol_size = val * mult;
        continue;
      }
      if (s[0] == 'w') continue;    /* working directory: accepted, unused */
      if (s[0] == 's' && s[1] == 'c' && s[2] == 's') continue;
      if (s[0] == 't') {
        const char *v = s + 1;
        if (*v == '=') v++;
        if (!str_ci_eq(v, "7z")) {
          zx_outs("\nERROR: only the 7z format is supported\n");
          return 2;
        }
        continue;
      }
      zx_outs("WARNING: switch ignored: ");
      zx_outs(a);
      zx_outs("\n");
      continue;
    }
    if (a[0] == '@') {
      if (!read_list_file(a + 1, specs, &nSpecs)) return 2;
      continue;
    }
    if (!archive) { archive = a; continue; }
    if (nSpecs < MAX_SPECS) specs[nSpecs++] = (char *)a;
  }

  if (!archive) {
    zx_outs("\nERROR: archive name is not specified\n");
    return 2;
  }



  /* "7z a -m0=BCJ2" alone stores the main stream uncompressed, like 7-Zip */
  if (opt.filter_set && opt.filter == ZX_FILTER_BCJ2 && !opt.method_set)
    opt.method = ZX_METHOD_COPY;

  if (opt.mt_threads > 1 && zx_os_is_win9x()) {
    opt.mt_threads = 1;
    zx_outs("NOTE: threads are disabled on Windows 95/98/ME, using one thread\n");
  }

  opt.excl = excl;
  opt.n_excl = nExcl;
  opt.incl = incl;
  opt.n_incl = nIncl;

  if (cmdIsAdd || cmdIsUpdate) {
    ZxItem *items = NULL;
    unsigned nItems = 0, cap = 0;
    unsigned k;
    int rc;

    /* -si: the payload arrives on stdin, so no file specs are needed */
    if (opt.stream_in) {
      char tmpName[Z7X_PATH_MAX];
      const char *siName = opt.stream_in_name[0] ? opt.stream_in_name : "stdin";
      ZxFile tf;
      U8 *io;
      unsigned nn = 0, i2;
      for (i2 = 0; archive[i2] && i2 + 8 < sizeof(tmpName); i2++) nn = i2 + 1;
      zx_memcpy(tmpName, archive, nn);
      zx_strcpy(tmpName + nn, sizeof(tmpName) - nn, ".si-tmp");
      io = (U8 *)zx_alloc(64 * 1024);
      if (!io || !zx_open_new(&tf, tmpName)) {
        if (io) zx_free(io);
        zx_outs("\nERROR: cannot buffer stdin\n");
        return 2;
      }
      for (;;) {
        U32 got = zx_read_stdin(io, 64 * 1024);
        if (!got) break;
        if (!zx_write(&tf, io, got)) {
          zx_close(&tf);
          zx_free(io);
          zx_unlink(tmpName);
          zx_outs("\nERROR: cannot buffer stdin\n");
          return 2;
        }
      }
      zx_close(&tf);
      zx_free(io);
      if (!collect_path(&items, &nItems, &cap, tmpName, siName, 0, &opt)) {
        zx_unlink(tmpName);
        if (items) zx_free(items);
        return 2;
      }
      opt.quiet = opt.quiet;   /* keep chatter */
      banner();
      rc = zx_archive_create(archive, items, nItems, &opt);
      zx_unlink(tmpName);
      if (items) zx_free(items);
      return rc;
    }

    if (nSpecs == 0) {
      zx_outs("\nERROR: no input files\n");
      return 2;
    }
    for (k = 0; k < nSpecs; k++) {
      if (!collect_spec(&items, &nItems, &cap, specs[k], &opt)) {
        if (items) zx_free(items);
        return 2;
      }
    }
    if (nItems == 0) {
      zx_outs("\nERROR: nothing to archive\n");
      if (items) zx_free(items);
      return 2;
    }
    banner();
    if (cmdIsUpdate) {
      rc = zx_archive_update(archive, items, nItems, &opt);
    } else if (opt.sfx) {
      char tmpArc[Z7X_PATH_MAX];
      unsigned nt = 0, it;
      for (it = 0; archive[it] && it + 9 < sizeof(tmpArc); it++) nt = it + 1;
      zx_memcpy(tmpArc, archive, nt);
      zx_strcpy(tmpArc + nt, sizeof(tmpArc) - nt, ".sfx-tmp");
      rc = zx_archive_create(tmpArc, items, nItems, &opt);
      if (rc == 0 && !zx_sfx_pack(archive, tmpArc)) rc = 2;
      zx_unlink(tmpArc);
    } else {
      rc = zx_archive_create(archive, items, nItems, &opt);
      if (rc == 0 && opt.delete_src) {
        for (k = 0; k < nItems; k++)
          if (!items[k].is_dir) zx_unlink(items[k].disk);
      }
    }
    if (items) zx_free(items);
    return rc;
  }

  if (cmdIsDelete) {
    if (nSpecs == 0) {
      zx_outs("\nERROR: no masks given for d\n");
      return 2;
    }
    banner();
    return zx_archive_delete(archive, specs, nSpecs, &opt);
  }

  if (cmdIsRename) {
    if (nSpecs < 2 || (nSpecs & 1)) {
      zx_outs("\nERROR: rn needs <old> <new> pairs\n");
      return 2;
    }
    banner();
    return zx_archive_rename(archive, specs, nSpecs / 2, &opt);
  }

  /* containers other than 7z (zip / tar / gzip / bzip2 / xz / lzma / iso)
   * are read by the xfmt backends; a 7z file never takes this branch */
  {
    extern int xf_cli_try(const char *arc, const char *outdir, char cmd,
                          const ZxOptions *opt, char **masks,
                          unsigned n_masks, int *code);
    int code = 0;
    if (xf_cli_try(archive, outDir, cmd[0], &opt, specs, nSpecs, &code))
      return code;
  }

  if (opt.stream_out) opt.quiet = 1;   /* stdout carries raw data only */
  else banner();
  return zx_archive_read(archive, outDir, cmd[0], &opt, specs, nSpecs);
}
