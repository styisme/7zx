/* extract.c -- list / test / extract 7z archives through the LZMA SDK decoder.
 *
 * The decoder (7zArcIn.c + 7zDec.c) is plain C and single threaded, which is
 * exactly what Windows 95 needs: no threads, no Unicode, no CRT.
 */
#include "z7x.h"

#include "7z.h"
#include "7zCrc.h"
#include "7zTypes.h"

static void *SzAlloc(ISzAllocPtr p, size_t size) { (void)p; return zx_alloc(size); }
static void SzFree(ISzAllocPtr p, void *addr) { (void)p; zx_free(addr); }
static const ISzAlloc g_Alloc = { SzAlloc, SzFree };

#define ZX_IO_BUF (64 * 1024)

#define ZX_MAX_VOL 1000

typedef struct {
  ILookInStream vt;
  ZxFile f;
  U64 streamSize;
  U64 bufStart;      /* absolute offset of buf[0] */
  size_t bufLen;
  size_t bufPos;
  U8 *buf;
  int error;
  /* multi-volume sets (-v): parts are numbered "<name>.001", ".002", ... */
  char volBase[Z7X_PATH_MAX];
  unsigned nParts;
  U64 partStart[ZX_MAX_VOL];
  U64 partSize[ZX_MAX_VOL];
  unsigned curPart;
} CLookStream;

static void VolNameOf(const char *base, unsigned part, char *out, size_t cap)
{
  unsigned n = 0, i;
  for (i = 0; base[i] && i + 6 < cap; i++) n = i + 1;
  zx_memcpy(out, base, n);
  out[n]     = '.';
  out[n + 1] = (char)('0' + (part / 100) % 10);
  out[n + 2] = (char)('0' + (part / 10) % 10);
  out[n + 3] = (char)('0' + part % 10);
  out[n + 4] = 0;
}

/* Recognise "...\name.7z.NNN" and enumerate the whole set. */
static int VolScan(CLookStream *ls, const char *path)
{
  size_t len = 0;
  const char *dot;
  unsigned first = 0, k, i;
  while (path[len]) len++;
  if (len < 5) return 0;
  dot = path + len - 4;
  if (dot[0] != '.') return 0;
  for (i = 1; i <= 3; i++) {
    if (dot[i] < '0' || dot[i] > '9') return 0;
    first = first * 10 + (unsigned)(dot[i] - '0');
  }
  if (len - 4 >= sizeof(ls->volBase)) return 0;
  zx_memcpy(ls->volBase, path, len - 4);
  ls->volBase[len - 4] = 0;

  {
    char nm[Z7X_PATH_MAX + 8];
    U64 pos = 0;
    ZxFile probe;
    k = 0;
    for (i = first; i < first + ZX_MAX_VOL; i++) {
      VolNameOf(ls->volBase, i, nm, sizeof(nm));
      if (!zx_exists(nm)) break;
      if (!zx_open_read(&probe, nm)) break;
      ls->partStart[k] = pos;
      ls->partSize[k] = zx_size(&probe);
      zx_close(&probe);
      pos += ls->partSize[k];
      k++;
    }
    if (k == 0) return 0;
    ls->nParts = k;
    ls->streamSize = pos;
  }
  return 1;
}

static SRes LsRefill(CLookStream *s)
{
  U32 got;
  s->bufStart += s->bufLen;
  s->bufLen = 0;
  s->bufPos = 0;
  if (s->bufStart >= s->streamSize) return SZ_OK;

  if (s->nParts) {
    /* locate the volume that holds bufStart and read inside that part only */
    unsigned p = s->nParts - 1;
    while (p > 0 && s->bufStart < s->partStart[p]) p--;
    {
      U64 off = s->bufStart - s->partStart[p];
      U64 left = s->partSize[p] - off;
      U32 want = ZX_IO_BUF;
      char nm[Z7X_PATH_MAX + 8];
      if (s->curPart != p + 1) {
        zx_close(&s->f);
        VolNameOf(s->volBase, p + 1, nm, sizeof(nm));
        if (!zx_open_read(&s->f, nm)) { s->error = 1; return SZ_ERROR_READ; }
        s->curPart = p + 1;
      }
      if (left < want) want = (U32)left;
      if (!zx_seek(&s->f, off)) { s->error = 1; return SZ_ERROR_READ; }
      got = zx_read(&s->f, s->buf, want);
      if (got == 0) { s->error = 1; return SZ_ERROR_READ; }
      s->bufLen = got;
      return SZ_OK;
    }
  }

  if (!zx_seek(&s->f, s->bufStart)) { s->error = 1; return SZ_ERROR_READ; }
  got = zx_read(&s->f, s->buf, ZX_IO_BUF);
  if (got == 0) { s->error = 1; return SZ_ERROR_READ; }
  s->bufLen = got;
  return SZ_OK;
}

static SRes LsLook(ILookInStreamPtr pp, const void **buf, size_t *size)
{
  CLookStream *s = (CLookStream *)(void *)pp;
  if (s->bufPos == s->bufLen)
    RINOK(LsRefill(s))
  {
    /* The SDK contract: hand out at most what the caller asked for. Without
     * the clamp a Copy coder copies a whole buffer into a much smaller
     * destination (heap corruption, "Unexpected end of archive"). */
    size_t avail = s->bufLen - s->bufPos;
    if (avail > *size) avail = *size;
    *buf = s->buf + s->bufPos;
    *size = avail;
  }
  return SZ_OK;
}

static SRes LsSkip(ILookInStreamPtr pp, size_t offset)
{
  CLookStream *s = (CLookStream *)(void *)pp;
  U64 target;
  if (s->bufPos + offset <= s->bufLen) {
    s->bufPos += offset;
    return SZ_OK;
  }
  target = s->bufStart + s->bufPos + offset;
  if (target > s->streamSize) target = s->streamSize;
  s->bufStart = target;
  s->bufLen = 0;
  s->bufPos = 0;
  return SZ_OK;
}

static SRes LsRead(ILookInStreamPtr pp, void *buf, size_t *size)
{
  CLookStream *s = (CLookStream *)(void *)pp;
  size_t want = *size, done = 0;
  U8 *dst = (U8 *)buf;
  (void)s;
  while (done < want) {
    const void *src;
    size_t n = want - done;      /* Look treats *size as the maximum */
    RINOK(LsLook(pp, &src, &n))
    if (n == 0) break;
    if (n > want - done) n = want - done;
    zx_memcpy(dst + done, src, n);
    RINOK(LsSkip(pp, n))
    done += n;
  }
  *size = done;
  return SZ_OK;
}

static SRes LsSeek(ILookInStreamPtr pp, Int64 *pos, ESzSeek origin)
{
  CLookStream *s = (CLookStream *)(void *)pp;
  U64 base = 0, target;
  switch (origin) {
    case SZ_SEEK_SET: base = 0; break;
    case SZ_SEEK_CUR: base = s->bufStart + s->bufPos; break;
    case SZ_SEEK_END: base = s->streamSize; break;
    default: return SZ_ERROR_PARAM;
  }
  if (*pos < 0) target = (base > (U64)(-(*pos))) ? base - (U64)(-(*pos)) : 0;
  else target = base + (U64)(*pos);
  if (target > s->streamSize) target = s->streamSize;
  s->bufStart = target;
  s->bufLen = 0;
  s->bufPos = 0;
  *pos = (Int64)target;
  return SZ_OK;
}

/* ------------------------------------------------------------- utilities */
/* shared case-insensitive matcher from util.c */
#define wild_match zx_wild_match

/* masks may be typed with either separator: "data/a.txt" == "data\a.txt" */
static void norm_sep(const char *in, char *out, size_t cap)
{
  size_t i = 0;
  for (; in[i] && i + 1 < cap; i++) out[i] = (in[i] == '/') ? '\\' : in[i];
  out[i] = 0;
}

static int name_selected(const char *arcName, char **masks, unsigned n)
{
  unsigned i;
  char nb[Z7X_PATH_MAX], mb[Z7X_PATH_MAX];
  if (!n) return 1;
  norm_sep(arcName, nb, sizeof(nb));
  for (i = 0; i < n; i++) {
    norm_sep(masks[i], mb, sizeof(mb));
    if (wild_match(mb, nb)) return 1;
    if (mb[0] == '*' && wild_match(mb, zx_path_base(nb))) return 1;
  }
  return 0;
}

/* -x!mask: applied to listing, testing and extraction alike */
static int name_excluded(const char *arcName, const ZxOptions *opt)
{
  unsigned i;
  if (!opt || !opt->n_excl || !opt->excl) return 0;
  for (i = 0; i < opt->n_excl; i++) {
    if (wild_match(opt->excl[i], arcName)) return 1;
    if (wild_match(opt->excl[i], zx_path_base(arcName))) return 1;
  }
  return 0;
}

/* strip drive / absolute / ".." components: an archive must never escape out_dir */
static int sanitize_rel_path(const char *in, char *out, size_t cap)
{
  const char *p = in;
  size_t o = 0;
  out[0] = 0;
  while (*p) {
    const char *e;
    size_t n;
    while (*p == '\\' || *p == '/') p++;
    if (!*p) break;
    e = p;
    while (*e && *e != '\\' && *e != '/') e++;
    n = (size_t)(e - p);
    if (n == 1 && p[0] == '.') { p = e; continue; }
    if (n == 2 && p[0] == '.' && p[1] == '.') { p = e; continue; }
    if (n >= 2 && p[1] == ':') { p = e; continue; }
    if (o + n + 2 > cap) return 0;
    if (o) out[o++] = '\\';
    zx_memcpy(out + o, p, n);
    o += n;
    p = e;
  }
  out[o] = 0;
  return o > 0;
}

static const char *sz_error_text(SRes res)
{
  switch (res) {
    case SZ_OK: return "Ok";
    case SZ_ERROR_NO_ARCHIVE: return "Can not open file as archive";
    case SZ_ERROR_ARCHIVE: return "Headers Error";
    case SZ_ERROR_UNSUPPORTED: return "Unsupported Method";
    case SZ_ERROR_MEM: return "Out of memory";
    case SZ_ERROR_CRC: return "CRC Failed";
    case SZ_ERROR_INPUT_EOF: return "Unexpected end of archive";
    case SZ_ERROR_READ: return "Read error";
    case SZ_ERROR_WRITE: return "Write error";
    case SZ_ERROR_PARAM: return "Bad parameters";
    default: return "Data Error";
  }
}

static U64 item_mtime(const CSzBitUi64s *t, unsigned i)
{
  if (!t->Vals || !t->Defs) return 0;
  if (!SzBitArray_Check(t->Defs, i)) return 0;
  return ((U64)t->Vals[i].High << 32) | (U64)t->Vals[i].Low;
}

static U32 item_attrib(const CSzBitUi32s *a, unsigned i, Bool isDir)
{
  if (!a->Vals || !a->Defs) return isDir ? 0x10u : 0x20u;
  if (!SzBitArray_Check(a->Defs, i)) return isDir ? 0x10u : 0x20u;
  return a->Vals[i];
}

static void print_attr(U32 attrib, Bool isDir, char *out)
{
  out[0] = isDir ? 'D' : '.';
  out[1] = (attrib & 0x01) ? 'R' : '.';
  out[2] = (attrib & 0x02) ? 'H' : '.';
  out[3] = (attrib & 0x04) ? 'S' : '.';
  out[4] = (attrib & 0x20) ? 'A' : '.';
  out[5] = 0;
}

static void print_attr5(U32 attrib, Bool isDir)
{
  char buf[8];
  print_attr(attrib, isDir, buf);
  zx_outs(buf);
}

/* ------------------------------------------------------- archive summary
 * Print the same kind of header block that 7-Zip prints for "l" and "t":
 *   Method = LZMA:18   Solid = +   Blocks = 1
 * Only the first folder's coder chain is described, which is what 7-Zip does.
 */
static U64 lzma_dict_from_props(const U8 *p, size_t n)
{
  if (n >= 5 && p[0] < 9 * 5 * 5)
    return (U64)p[1] | ((U64)p[2] << 8) | ((U64)p[3] << 16) | ((U64)p[4] << 24);
  return 0;
}

static U64 lzma2_dict_from_props(const U8 *p, size_t n)
{
  unsigned v;
  if (n < 1) return 0;
  v = p[0];
  if (v > 40) return (U64)0xFFFFFFFFu;
  return ((U64)2 | (v & 1)) << (v / 2 + 11);
}

static void print_method(U32 id, const U8 *props, size_t propsSize)
{
  U64 dict = 0;
  const char *name;

  switch (id) {
    case 0x00:        name = "Copy";   break;
    case 0x21:        name = "LZMA2";  dict = lzma2_dict_from_props(props, propsSize); break;
    case 0x030101:    name = "LZMA";   dict = lzma_dict_from_props(props, propsSize); break;
    case 0x03030103:  name = "BCJ";    break;
    case 0x0303011B:  name = "BCJ2";   break;
    case 0x030401:    name = "PPMD";   break;
    case 0x03:        name = "Delta";  break;
    case 0x06F10701:  name = "7zAES";  break;
    default:          name = "Unknown"; break;
  }
  zx_outs(name);
  if (dict > 1) {
    U64 d = 1;
    unsigned lg = 0;
    while ((d << 1) <= dict && lg < 40) { d <<= 1; lg++; }
    zx_outs(":");
    if (d == dict) zx_outi((int)lg);
    else zx_outsize(dict);
  }
}

static void print_archive_info(const CSzArEx *db, const char *arcPath)
{
  U64 physSize = 0, packed = 0, headers = 0;
  U32 attrib = 0, nSolid = 0;
  U64 mtime = 0;
  Bool isDir = 0;
  unsigned f, j;

  zx_stat(arcPath, &physSize, &attrib, &mtime, &isDir);
  if (db->db.PackPositions && db->db.NumPackStreams)
    packed = db->db.PackPositions[db->db.NumPackStreams];
  if (physSize > packed) headers = physSize - packed;

  zx_outs("--\nPath = ");
  zx_outs(arcPath);
  zx_outs("\nType = 7z\n");
  zx_outs("Physical Size = ");
  zx_outsize(physSize);
  zx_outs("\n");
  if (headers) {
    zx_outs("Headers Size = ");
    zx_outsize(headers);
    zx_outs("\n");
  }
  if (db->db.NumFolders) {
    /* folders live in the coder blob; parse the first one on demand */
    CSzData sd;
    CSzFolder folder;
    const Byte *propsData = db->db.CodersData + db->db.FoCodersOffsets[0];
    sd.Data = propsData;
    sd.Size = db->db.FoCodersOffsets[1] - db->db.FoCodersOffsets[0];
    if (SzGetNextFolderItem(&folder, &sd) == SZ_OK) {
      if (folder.NumCoders) zx_outs("Method = ");
      for (j = 0; j < folder.NumCoders; j++) {
        if (j) zx_outs(" ");
        print_method(folder.Coders[j].MethodID,
                     propsData + folder.Coders[j].PropsOffset,
                     folder.Coders[j].PropsSize);
      }
      zx_outs("\n");
    }
  }
  /* solid: some folder holds more than one file *with data* (empty files and
     directories are mapped to a folder too, but they carry no stream) */
  for (f = 0; f < db->db.NumFolders && !nSolid; f++) {
    U32 i, n = 0;
    for (i = db->FolderToFile[f]; i < db->FolderToFile[f + 1]; i++) {
      if (SzArEx_IsDir(db, i)) continue;
      if (SzArEx_GetFileSize(db, i) == 0) continue;
      if (++n > 1) { nSolid = 1; break; }
    }
  }
  zx_outs("Solid = ");
  zx_outs(nSolid ? "+\n" : "-\n");
  zx_outs("Blocks = ");
  zx_outi((int)db->db.NumFolders);
  zx_outs("\n\n");
}

static void print_time(U64 ft)
{
  U32 y, mo, d, hh, mi, ss;
  if (ft == 0) { zx_outs("                   "); return; }
  zx_ft_to_parts(ft, &y, &mo, &d, &hh, &mi, &ss);
  zx_outpad(y, 4);
  zx_outs("-");
  if (mo < 10) zx_outs("0");
  zx_outi(mo);
  zx_outs("-");
  if (d < 10) zx_outs("0");
  zx_outi(d);
  zx_outs(" ");
  if (hh < 10) zx_outs("0");
  zx_outi(hh);
  zx_outs(":");
  if (mi < 10) zx_outs("0");
  zx_outi(mi);
  zx_outs(":");
  if (ss < 10) zx_outs("0");
  zx_outi(ss);
}

static void make_dirs_for(const char *full)
{
  char tmp[Z7X_PATH_MAX * 2];
  size_t k;
  zx_strcpy(tmp, sizeof(tmp), full);
  for (k = 1; tmp[k]; k++) {
    if (tmp[k] == '\\' || tmp[k] == '/') {
      char save = tmp[k];
      tmp[k] = 0;
      if (tmp[k - 1] != ':') zx_mkdir(tmp);
      tmp[k] = save;
    }
  }
}

/* Coders this build cannot decode. Such archives can still be *listed* (the
 * header is plain), so this only guards t/x/e and reports the real reason
 * instead of the decoder's generic "CRC Failed". */
enum { UNSUP_NONE = 0, UNSUP_AES = 1 };

static int unsupported_kind(const CSzArEx *db)
{
  unsigned f;
  for (f = 0; f < db->db.NumFolders; f++) {
    CSzData sd;
    CSzFolder folder;
    unsigned c;
    sd.Data = db->db.CodersData + db->db.FoCodersOffsets[f];
    sd.Size = db->db.FoCodersOffsets[f + 1] - db->db.FoCodersOffsets[f];
    if (SzGetNextFolderItem(&folder, &sd) != SZ_OK) continue;
    for (c = 0; c < folder.NumCoders; c++) {
      UInt32 id = folder.Coders[c].MethodID;
      if (id == 0x06F10701) return UNSUP_AES;
    }
  }
  return UNSUP_NONE;
}

/* ------------------------------------------------------------ entry point */
int zx_archive_read(const char *arc_path, const char *out_dir, char cmd,
                    const ZxOptions *opt, char **masks, unsigned n_masks)
{
  ZxFile f;
  CLookStream ls;
  CSzArEx db;
  U32 blockIndex = 0xFFFFFFFF;
  Byte *outBuffer = NULL;
  size_t outBufferSize = 0;
  unsigned i;
  SRes res;
  int ret = 0;
  U64 totalSize = 0, totalPacked = 0;
  unsigned nFiles = 0, nErrors = 0;
  int cancelled = 0;

  if (!zx_open_read(&f, arc_path)) {
    zx_outs("\nERROR: cannot open ");
    zx_outs(arc_path);
    zx_outs("\n");
    return 2;
  }

  zx_memset(&ls, 0, sizeof(ls));
  ls.vt.Look = LsLook;
  ls.vt.Skip = LsSkip;
  ls.vt.Read = LsRead;
  ls.vt.Seek = LsSeek;
  ls.f = f;
  ls.streamSize = zx_size(&f);
  if (VolScan(&ls, arc_path)) ls.curPart = 1;   /* -v set: read across parts */
  ls.buf = (U8 *)zx_alloc(ZX_IO_BUF);
  if (!ls.buf) { zx_close(&f); zx_outs("\nERROR: out of memory\n"); return 2; }

  SzArEx_Init(&db);
  res = SzArEx_Open(&db, &ls.vt, &g_Alloc, &g_Alloc);
  if (res != SZ_OK) {
    zx_outs("\nERROR: ");
    zx_outs(sz_error_text(res));
    zx_outs(" : ");
    zx_outs(arc_path);
    zx_outs("\n");
    if (res != SZ_ERROR_UNSUPPORTED && zx7z_have_password() && zx7z_aes_used())
      zx_outs("NOTE: the archive was decrypted but the result is invalid - the\n"
              "      password is most likely wrong.\n");
    if (res == SZ_ERROR_UNSUPPORTED)
      zx_outs("NOTE: this is usually an AES encrypted header (-mhe).\n"
              "      Pass the password:  -pPASSWORD\n");
    SzArEx_Free(&db, &g_Alloc);
    zx_free(ls.buf);
    zx_close(&f);
    return 2;
  }

  if (db.db.PackPositions)
    totalPacked = db.db.PackPositions[db.db.NumPackStreams];

  if (cmd != 'l') {
    int kind = unsupported_kind(&db);
    if (kind == UNSUP_AES && zx7z_have_password())
      kind = UNSUP_NONE;              /* the AES coder has a password now */
    if (kind != UNSUP_NONE) {
      zx_outs("\nERROR: ");
      zx_outs(arc_path);
      zx_outs(" is encrypted with 7zAES.\n");
      zx_outs("      Supply the password:  7zx x \"");
      zx_outs(zx_path_base(arc_path));
      zx_outs("\" -pPASSWORD -oDIR\n");
      zx_outs("      (the file list needs no password: 7zx l shows it)\n");
      SzArEx_Free(&db, &g_Alloc);
      zx_free(ls.buf);
      zx_close(&f);
      return 2;
    }
  }

  if (cmd == 'l') {
    print_archive_info(&db, arc_path);
    if (!opt->slt) {
      zx_outs("   Date      Time    Attr         Size   Compressed  Name\n");
      zx_outs("------------------- ----- ------------ ------------  ------------------------\n");
    }
  } else if (cmd == 't') {
    print_archive_info(&db, arc_path);
  } else if (!opt->quiet) {
    zx_outs("Extracting archive: ");
    zx_outs(arc_path);
    zx_outs("\n\n");
  }

  for (i = 0; i < db.NumFiles; i++) {
    size_t nameLen = SzArEx_GetFileNameUtf16(&db, i, NULL);
    U16 *u16;
    char name[Z7X_PATH_MAX];
    Bool isDir = SzArEx_IsDir(&db, i) ? 1 : 0;
    U64 size = SzArEx_GetFileSize(&db, i);
    U32 attrib = item_attrib(&db.Attribs, i, isDir);
    U64 mtime = item_mtime(&db.MTime, i);
    size_t offset = 0, outSize = 0;

    u16 = (U16 *)zx_alloc((nameLen + 1) * sizeof(U16));
    if (!u16) break;
    SzArEx_GetFileNameUtf16(&db, i, u16);
    zx_utf16_to_ansi((const U8 *)u16, (unsigned)(nameLen * 2), name, sizeof(name));
    zx_free(u16);

    if (name_excluded(name, opt)) continue;

    nFiles++;
    totalSize += size;

    if (cmd == 'l') {
      U32 folder = db.FileToFolder ? db.FileToFolder[i] : (U32)-1;
      Bool havePacked = 0;
      U64 packedShown = 0;
      char attr[8];
      if (!isDir && folder != (U32)-1 && folder < db.db.NumFolders) {
        if (SzAr_GetFolderUnpackSize(&db.db, folder) == size &&
            db.db.PackPositions && db.db.FoStartPackStreamIndex) {
          UInt32 a = db.db.FoStartPackStreamIndex[folder];
          UInt32 b = db.db.FoStartPackStreamIndex[folder + 1];
          packedShown = db.db.PackPositions[b] - db.db.PackPositions[a];
          havePacked = 1;
        }
      }
      if (opt->slt) {
        /* 7-Zip -slt layout: one property block per item, no table */
        zx_outs("Path = ");
        zx_outs(name);
        zx_outs("\nSize = ");
        zx_outi(size);
        zx_outs("\nPacked Size = ");
        if (isDir) zx_outs("");
        else if (havePacked) zx_outi(packedShown);
        zx_outs("\nModified = ");
        if (mtime) print_time(mtime);
        zx_outs("\nAttributes = ");
        print_attr5(attrib, isDir);
        zx_outs("\nCRC = ");
        if (!isDir && db.CRCs.Vals && db.CRCs.Defs && SzBitArray_Check(db.CRCs.Defs, i))
          zx_outhex(db.CRCs.Vals[i], 8);
        zx_outs("\nBlock = ");
        if (folder != (U32)-1) zx_outi(folder); else zx_outs("");
        zx_outs("\n\n");
        continue;
      }
      print_time(mtime);
      print_attr(attrib, isDir, attr);
      zx_outs(" ");
      zx_outs(attr);
      zx_outs(" ");
      zx_outsize(size);
      zx_outs(" ");
      if (isDir) zx_outs("            ");
      else if (havePacked) zx_outsize(packedShown);
      else zx_outs("         ...");
      zx_outs("  ");
      zx_outs(name);
      zx_outs("\n");
      continue;
    }

    if (!name_selected(name, masks, n_masks)) continue;

    if (cmd != 'l') {
      zx_progress(name, i + 1, db.NumFiles);
      if (zx_cancelled()) { ret = 1; cancelled = 1; break; }
    }

    if (isDir) {
      if (cmd == 'x') {
        char rel[Z7X_PATH_MAX], full[Z7X_PATH_MAX * 2];
        if (sanitize_rel_path(name, rel, sizeof(rel))) {
          zx_path_to_native(rel);
          if (out_dir && *out_dir) zx_path_join(full, sizeof(full), out_dir, rel);
          else zx_strcpy(full, sizeof(full), rel);
          zx_mkdir(full);
        }
      }
      continue;
    }

    res = SzArEx_Extract(&db, &ls.vt, i, &blockIndex, &outBuffer, &outBufferSize,
                         &offset, &outSize, &g_Alloc, &g_Alloc);
    if (res != SZ_OK) {
      zx_outs("\nERROR: ");
      zx_outs(sz_error_text(res));
      zx_outs(" : ");
      zx_outs(name);
      zx_outs("\n");
      nErrors++;
      continue;
    }
    if (cmd == 't') continue;
    if ((U64)outSize != size) {
      zx_outs("\nERROR: size mismatch : ");
      zx_outs(name);
      zx_outs("\n");
      nErrors++;
      continue;
    }

    if (opt->stream_out) {
      if (outSize) zx_out((const char *)(outBuffer + offset), outSize);
      continue;
    }

    {
      char rel[Z7X_PATH_MAX], full[Z7X_PATH_MAX * 2];
      if (!sanitize_rel_path(name, rel, sizeof(rel))) {
        zx_outs("Skipping unsafe path: ");
        zx_outs(name);
        zx_outs("\n");
        continue;
      }
      if (cmd == 'e') zx_strcpy(rel, sizeof(rel), zx_path_base(rel));
      zx_path_to_native(rel);
      if (out_dir && *out_dir) zx_path_join(full, sizeof(full), out_dir, rel);
      else zx_strcpy(full, sizeof(full), rel);

      make_dirs_for(full);

      {
        ZxFile wf;
        if (!opt->overwrite && zx_exists(full)) {
          zx_outs("Skipping existing: ");
          zx_outs(rel);
          zx_outs("\n");
        } else if (!zx_open_new(&wf, full)) {
          zx_outs("\nERROR: cannot create ");
          zx_outs(full);
          zx_outs("\n");
          nErrors++;
        } else {
          if (outSize && !zx_write(&wf, outBuffer + offset, (U32)outSize)) {
            zx_outs("\nERROR: write failed: ");
            zx_outs(full);
            zx_outs("\n");
            nErrors++;
          }
          zx_close(&wf);
          if (mtime) zx_set_mtime(full, mtime);
          zx_set_attrib(full, attrib);
        }
      }
    }
  }

  if (outBuffer) {
    zx_free(outBuffer);
    outBuffer = NULL;
  }

  if (cmd == 'l' && !opt->slt) {
    zx_outs("------------------- ----- ------------ ------------  ------------------------\n");
    zx_outpad(nFiles, 19);
    zx_outs("       ");
    zx_outsize(totalSize);
    zx_outs(" ");
    zx_outsize(totalPacked);
    zx_outs("\n");
  }

  if (cancelled)
    zx_outs("\nCancelled.\n");
  else if (nErrors) {
    zx_outs("\nERRORS FOUND: ");
    zx_outi(nErrors);
    zx_outs("\n");
    if (cmd != 'l' && zx7z_aes_used())
      zx_outs("NOTE: the data is AES-256 encrypted; a CRC failure here almost\n"
              "      always means the password is wrong.\n");
    ret = 1;
  } else if (!opt->quiet) {
    if (cmd != 'l') zx_outs("\nEverything is Ok\n");
    zx_outs("Files: ");
    zx_outi(nFiles);
    zx_outs(", Size: ");
    zx_outi(totalSize);
    zx_outs("\n");
  }

  SzArEx_Free(&db, &g_Alloc);
  zx_free(ls.buf);
  zx_close(&f);
  return ret;
}

/* ---------------------------------------------------- GUI support: listing */
/* Return every entry of the archive in one array. The GUI list view uses this
 * instead of the text table; the code path is the same SzArEx reading. */
int zx_archive_list(const char *arc_path, const ZxOptions *opt,
                    ZxEntry **out, unsigned *count)
{
  ZxFile f;
  CLookStream ls;
  CSzArEx db;
  unsigned i;
  SRes res;
  ZxEntry *arr = NULL;
  unsigned n = 0, cap = 0;

  *out = NULL;
  *count = 0;
  if (!zx_open_read(&f, arc_path)) return 2;

  zx_memset(&ls, 0, sizeof(ls));
  ls.vt.Look = LsLook;
  ls.vt.Skip = LsSkip;
  ls.vt.Read = LsRead;
  ls.vt.Seek = LsSeek;
  ls.f = f;
  ls.streamSize = zx_size(&f);
  if (VolScan(&ls, arc_path)) ls.curPart = 1;   /* -v set: read across parts */
  ls.buf = (U8 *)zx_alloc(ZX_IO_BUF);
  if (!ls.buf) { zx_close(&f); return 2; }

  SzArEx_Init(&db);
  res = SzArEx_Open(&db, &ls.vt, &g_Alloc, &g_Alloc);
  if (res != SZ_OK) {
    SzArEx_Free(&db, &g_Alloc);
    zx_free(ls.buf);
    zx_close(&f);
    return 2;
  }

  for (i = 0; i < db.NumFiles; i++) {
    size_t nameLen = SzArEx_GetFileNameUtf16(&db, i, NULL);
    U16 *u16;
    ZxEntry e;
    U32 folder;

    if (n == cap) {
      unsigned ncap = cap ? cap * 2 : 64;
      ZxEntry *p = (ZxEntry *)zx_alloc((size_t)ncap * sizeof(ZxEntry));
      if (!p) break;
      if (arr) { zx_memcpy(p, arr, (size_t)n * sizeof(ZxEntry)); zx_free(arr); }
      arr = p;
      cap = ncap;
    }
    zx_memset(&e, 0, sizeof(e));
    u16 = (U16 *)zx_alloc((nameLen + 1) * sizeof(U16));
    if (!u16) break;
    SzArEx_GetFileNameUtf16(&db, i, u16);
    zx_utf16_to_ansi((const U8 *)u16, (unsigned)(nameLen * 2),
                     e.name, sizeof(e.name));
    zx_free(u16);

    e.is_dir = SzArEx_IsDir(&db, i) ? 1 : 0;
    e.size = SzArEx_GetFileSize(&db, i);
    e.attrib = item_attrib(&db.Attribs, i, e.is_dir);
    e.mtime = item_mtime(&db.MTime, i);
    folder = db.FileToFolder ? db.FileToFolder[i] : (U32)-1;
    if (!e.is_dir && folder != (U32)-1 && folder < db.db.NumFolders) {
      if (SzAr_GetFolderUnpackSize(&db.db, folder) == e.size &&
          db.db.PackPositions && db.db.FoStartPackStreamIndex) {
        UInt32 a = db.db.FoStartPackStreamIndex[folder];
        UInt32 b = db.db.FoStartPackStreamIndex[folder + 1];
        e.packed = db.db.PackPositions[b] - db.db.PackPositions[a];
        e.has_packed = 1;
      }
    }
    if (!e.is_dir && db.CRCs.Vals && db.CRCs.Defs &&
        SzBitArray_Check(db.CRCs.Defs, i)) {
      e.crc = db.CRCs.Vals[i];
      e.has_crc = 1;
    }
    arr[n++] = e;
  }

  SzArEx_Free(&db, &g_Alloc);
  zx_free(ls.buf);
  zx_close(&f);
  *out = arr;
  *count = n;
  return 0;
}
