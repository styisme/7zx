/* winui.c -- 7zx graphical front end (Windows 95 .. 11)
 *
 * Design rules, all forced by Windows 95:
 *   - plain user32 controls only: BUTTON / EDIT / LISTBOX.  No comctl32, so
 *     the window does not depend on which version of IE is installed.
 *   - ANSI APIs and English labels: a Win95 install may use any OEM code page,
 *     so runtime text stays ASCII (Chinese lives in the docs, not the UI).
 *   - no CRT: every string/number conversion is done by hand.
 *   - the archive engine is the very same create.c / extract.c used by the
 *     console build; this file only drives it and paints the progress.
 *
 * The window is laid out like 7-Zip's file manager: path row on top, entry
 * list in the middle, log at the bottom, status/progress strip at the very
 * bottom.
 */
#include "../z7x.h"
#include "../version_gen.h"

#define _WIN32_IE 0x0400
#define _WIN32_WINDOWS 0x0400
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>

#define ID_LIST        1001
#define ID_LOG         1002
#define ID_PATH        1003
#define ID_PASS        1004
#define ID_BROWSE      1005
#define ID_EXTRACT     1006
#define ID_ADD         1007
#define ID_TEST        1008
#define ID_CANCEL      1009
#define ID_STATUS      1010
#define ID_PASSLBL     1011
#define ID_TREE        1012
#define ID_OPEN        1100
#define ID_CLOSE       1101
#define ID_EXIT        1102
#define ID_MENU_ADDF   1103
#define ID_MENU_EXTR   1104
#define ID_MENU_TEST   1105
#define ID_MENU_DEL    1106
#define ID_MENU_ABOUT  1107
#define ID_MENU_REG    1108
#define ID_MENU_UNREG  1109

#define STATUS_CLASS   "Z7xStatus"

/* Build with -DZ7X_UI_TRACE and run wine with WINEDEBUG=+debugstr to follow
 * window creation when something is not painted as expected. */
#ifdef Z7X_UI_TRACE
#include <stdio.h>
static char tr_buf[256];
#define TRACE(msg) do { const char *m_ = (msg); size_t i_ = 0; \
    while (m_[i_] && i_ < sizeof(tr_buf) - 1) { tr_buf[i_] = m_[i_]; i_++; } \
    tr_buf[i_] = 0; OutputDebugStringA(tr_buf); OutputDebugStringA("\n"); } while (0)
#else
#define TRACE(msg) ((void)0)
#endif

/* build number as a string literal, so no CRT int-to-text is needed here */
#define Z7X_STR2(x) #x
#define Z7X_STR(x)  Z7X_STR2(x)
#define Z7X_BUILD_STR Z7X_STR(Z7X_BUILD_NUMBER)

static HINSTANCE g_inst;
static HWND g_main, g_list, g_log, g_path, g_pass, g_btnCancel, g_status;
static HWND g_btnBrowse, g_btnExtract, g_btnAdd, g_btnTest, g_lblPass;
static HWND g_tree;                 /* SysTreeView32, only if comctl32 loaded */
static int  g_treeOk;               /* 0 = plain single list (no comctl32) */
static char g_curDir[Z7X_PATH_MAX]; /* folder currently shown in the list */
static int  g_treeDirty = 1;        /* rebuild the tree on next refresh */
static int  g_quiet;                /* suppress tree notifications while rebuilding */
static HFONT g_fontFixed, g_fontUI;
static char  g_arc[Z7X_PATH_MAX];
static int   g_busy;
static volatile int g_cancelFlag;
static unsigned g_progDone, g_progTotal;
static char  g_progItem[Z7X_PATH_MAX];
static char  g_startArc[Z7X_PATH_MAX];   /* archive given on the command line */
static ZxEntry *g_view;                  /* snapshot that backs the list box */
static unsigned *g_viewIdx;              /* list row -> index inside g_view */
static unsigned g_viewShown;
static WNDPROC g_listProc;               /* original list box proc (drag out) */
static POINT   g_dragFrom;
static int     g_dragArmed;

/* ------------------------------------------------------------ tiny helpers */
static size_t s_len(const char *s) { return zx_strlen(s); }

static size_t u64_str(U64 v, char *buf)
{
  char tmp[24];
  size_t i = 0, n = 0;
  if (!v) { buf[0] = '0'; buf[1] = 0; return 1; }
  while (v) { tmp[i++] = (char)('0' + (int)(v % 10)); v /= 10; }
  while (i) buf[n++] = tmp[--i];
  buf[n] = 0;
  return n;
}

static void u64_grouped(U64 v, char *buf)
{
  char raw[24];
  size_t n = u64_str(v, raw);
  size_t out = 0, i;
  for (i = 0; i < n; i++) {
    size_t left = n - i;
    if (i && (left % 3) == 0) buf[out++] = ',';
    buf[out++] = raw[i];
  }
  buf[out] = 0;
}

/* ------------------------------------------------------------ name helpers */
static int last_sep(const char *s)
{
  int i, cut = -1;
  for (i = 0; s[i]; i++)
    if (s[i] == '\\' || s[i] == '/') cut = i;
  return cut;
}

static const char *leaf_of(const char *name)
{
  int cut = last_sep(name);
  return cut < 0 ? name : name + cut + 1;
}

static void parent_of(const char *name, char *out, size_t cap)
{
  int cut = last_sep(name), i;
  if (cut < 0) { out[0] = 0; return; }
  if ((size_t)cut >= cap) cut = (int)cap - 1;
  for (i = 0; i < cut; i++) out[i] = name[i];
  out[cut] = 0;
}

/* is this entry a direct child of dir ("" = archive root)? */
static int in_dir(const char *name, const char *dir)
{
  char par[Z7X_PATH_MAX];
  parent_of(name, par, sizeof(par));
  return zx_streq_no_case(par, dir);
}

/* --------------------------------------------------------------- folder tree
 * The tree view comes from comctl32, which ships with Windows 95 but is loaded
 * dynamically: if the DLL is missing or too old the GUI keeps working as a
 * plain flat list.  Never a static import, so the exe still starts on a system
 * without comctl32 at all.
 */
#define TREE_MAX_NODES 2048

typedef struct {
  char       path[Z7X_PATH_MAX];
  HTREEITEM  item;
} TreeNode;

static TreeNode g_nodes[TREE_MAX_NODES];
static unsigned g_nNodes;
static HTREEITEM g_treeRoot;

static HTREEITEM tree_find(const char *path)
{
  unsigned i;
  for (i = 0; i < g_nNodes; i++)
    if (zx_streq_no_case(g_nodes[i].path, path)) return g_nodes[i].item;
  return NULL;
}

static HTREEITEM tree_add(HTREEITEM parent, const char *path, const char *label)
{
  TVINSERTSTRUCTA ins;
  HTREEITEM h;
  if (g_nNodes >= TREE_MAX_NODES) return NULL;
  zx_memset(&ins, 0, sizeof(ins));
  ins.hParent = parent;
  ins.hInsertAfter = TVI_LAST;
  ins.item.mask = TVIF_TEXT | TVIF_PARAM;
  ins.item.pszText = (char *)label;
  ins.item.lParam = (LPARAM)g_nNodes;          /* index into g_nodes */
  h = (HTREEITEM)SendMessageA(g_tree, TVM_INSERTITEMA, 0, (LPARAM)&ins);
  if (!h) return NULL;
  zx_strcpy(g_nodes[g_nNodes].path, sizeof(g_nodes[0].path), path);
  g_nodes[g_nNodes].item = h;
  g_nNodes++;
  return h;
}

static HTREEITEM tree_ensure(const char *path)
{
  char par[Z7X_PATH_MAX];
  HTREEITEM h, parent;
  if (!path[0]) return g_treeRoot;
  h = tree_find(path);
  if (h) return h;
  parent_of(path, par, sizeof(par));
  parent = par[0] ? tree_ensure(par) : g_treeRoot;
  return tree_add(parent ? parent : g_treeRoot, path, leaf_of(path));
}

static void tree_build(const ZxEntry *arr, unsigned n, const char *rootLabel)
{
  unsigned i;
  if (!g_treeOk || !g_tree) return;
  SendMessageA(g_tree, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT);
  g_nNodes = 0;
  g_treeRoot = tree_add(TVI_ROOT, "", rootLabel);
  for (i = 0; i < n; i++) {
    const char *name = arr[i].name;
    int cut, k, base = 0;
    /* every folder prefix of this entry must exist as a node */
    for (k = 0; name[k]; k++) {
      if (name[k] == '\\' || name[k] == '/') {
        char prefix[Z7X_PATH_MAX];
        int len = k - base;
        if (len > 0) {
          if (len > (int)sizeof(prefix) - 1) len = (int)sizeof(prefix) - 1;
          zx_memcpy(prefix, name + base, (size_t)len);
          prefix[len] = 0;
          /* rebuild the full path, not just the last segment */
          {
            char full[Z7X_PATH_MAX];
            zx_memcpy(full, name, (size_t)k);
            full[k] = 0;
            tree_ensure(full);
            (void)prefix;
          }
        }
        base = k + 1;
      }
    }
    if (arr[i].is_dir) {
      char full[Z7X_PATH_MAX];
      zx_strcpy(full, sizeof(full), name);
      cut = (int)zx_strlen(full);
      while (cut > 0 && (full[cut - 1] == '\\' || full[cut - 1] == '/'))
        full[--cut] = 0;
      tree_ensure(full);
    }
  }
  if (g_treeRoot) {
    SendMessageA(g_tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)g_treeRoot);
    g_quiet = 1;
    SendMessageA(g_tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)g_treeRoot);
    g_quiet = 0;
  }
}

static void tree_clear(void)
{
  if (!g_treeOk || !g_tree) return;
  SendMessageA(g_tree, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT);
  g_nNodes = 0;
  g_treeRoot = NULL;
}

/* "%name" padded to width, then " size" right aligned: the list line */
static void make_line(const char *disp, const ZxEntry *e, char *line, size_t cap)
{
  char sizeBuf[32], packedBuf[32];
  size_t n = 0, i;

  if (e->is_dir) { sizeBuf[0] = 0; packedBuf[0] = 0; }
  else u64_grouped(e->size, sizeBuf);
  if (e->is_dir) packedBuf[0] = 0;
  else if (e->has_packed) u64_grouped(e->packed, packedBuf);
  else { packedBuf[0] = '.'; packedBuf[1] = '.'; packedBuf[2] = '.'; packedBuf[3] = 0; }

  if (e->is_dir) {
    line[n++] = '[';
    for (i = 0; disp[i] && n + 3 < cap; i++) line[n++] = disp[i];
    line[n++] = ']';
  } else {
    for (i = 0; disp[i] && n + 1 < cap; i++) line[n++] = disp[i];
  }
  while (n < 48 && n + 1 < cap) line[n++] = ' ';

  i = s_len(sizeBuf);
  while (i < 12 && n + 1 < cap) { line[n++] = ' '; i++; }
  for (i = 0; sizeBuf[i] && n + 1 < cap; i++) line[n++] = sizeBuf[i];

  for (i = 0; i < 4 && n + 1 < cap; i++) line[n++] = ' ';
  i = s_len(packedBuf);
  while (i < 10 && n + 1 < cap) { line[n++] = ' '; i++; }
  for (i = 0; packedBuf[i] && n + 1 < cap; i++) line[n++] = packedBuf[i];

  line[n] = 0;
}

/* --------------------------------------------------------------- log sink */
static void log_append(const char *s, size_t n)
{
  char buf[300];
  int len;

  if (!g_log || !s) return;
  if (!n) n = zx_strlen(s);       /* n == 0 means "use the terminator" */
  if (!n) return;

  len = (int)SendMessageA(g_log, WM_GETTEXTLENGTH, 0, 0);
  if (len > 200000) {                       /* keep the control responsive */
    SendMessageA(g_log, EM_SETSEL, 0, 40000);
    SendMessageA(g_log, EM_REPLACESEL, FALSE, (LPARAM)"");
  }

  /* the engine hands us (pointer, length) slices that are often not NUL
   * terminated (single characters out of a number buffer), and EM_REPLACESEL
   * needs a C string, so each slice is copied into a local, terminated buffer */
  while (n) {
    size_t k = n < sizeof(buf) - 1 ? n : sizeof(buf) - 1;
    zx_memcpy(buf, s, k);
    buf[k] = 0;
    SendMessageA(g_log, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageA(g_log, EM_REPLACESEL, FALSE, (LPARAM)buf);
    s += k;
    n -= k;
  }
}

/* --------------------------------------------------- progress / cancel API */
static void on_progress(const char *item, unsigned done, unsigned total)
{
  MSG msg;
  g_progDone = done;
  g_progTotal = total;
  if (item) zx_strcpy(g_progItem, sizeof(g_progItem), item);
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
  while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
    if (!IsDialogMessageA(g_main, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
  }
}

static int on_cancel(void) { return g_cancelFlag; }

/* --------------------------------------------------------------- job runner */
static void busy_begin(void)
{
  g_busy = 1;
  g_cancelFlag = 0;
  g_progDone = g_progTotal = 0;
  g_progItem[0] = 0;
  EnableWindow(g_btnBrowse, FALSE);
  EnableWindow(g_btnExtract, FALSE);
  EnableWindow(g_btnAdd, FALSE);
  EnableWindow(g_btnTest, FALSE);
  EnableWindow(g_btnCancel, TRUE);
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
}

static void busy_end(void)
{
  g_busy = 0;
  g_progDone = g_progTotal = 0;
  g_progItem[0] = 0;
  EnableWindow(g_btnBrowse, TRUE);
  EnableWindow(g_btnCancel, FALSE);
  EnableWindow(g_btnExtract, g_arc[0] != 0);
  EnableWindow(g_btnAdd, g_arc[0] != 0);
  EnableWindow(g_btnTest, g_arc[0] != 0);
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
}

/* ------------------------------------------------------------- entry list */
static void refresh_list(void)
{
  ZxEntry *arr = NULL;
  unsigned n = 0, i, shown = 0;
  char line[Z7X_PATH_MAX + 96];

  SendMessageA(g_list, LB_RESETCONTENT, 0, 0);
  if (g_view) { zx_free(g_view); g_view = NULL; }
  if (g_viewIdx) { zx_free(g_viewIdx); g_viewIdx = NULL; }
  g_viewShown = 0;
  if (!g_arc[0]) {
    SetWindowTextA(g_main, "7zx - 7-Zip engine for Windows 95 .. 11");
    return;
  }
  if (zx_archive_list(g_arc, NULL, &arr, &n) != 0) {
    log_append("Cannot read the archive header (encrypted header or BCJ2).\r\n", 0);
    return;
  }
  if (g_treeOk && g_treeDirty) {
    g_quiet = 1;
    tree_build(arr, n, zx_path_base(g_arc));
    g_curDir[0] = 0;
    g_quiet = 0;
    g_treeDirty = 0;
  }
  for (i = 0; i < n; i++) {
    const char *disp;
    if (g_treeOk) {
      /* folder view: only the entries that live directly in g_curDir */
      if (!in_dir(arr[i].name, g_curDir)) continue;
      disp = leaf_of(arr[i].name);
      if (!disp[0]) continue;                 /* the folder itself */
    } else {
      disp = arr[i].name;                     /* flat view: full path */
    }
    make_line(disp, &arr[i], line, sizeof(line));
    SendMessageA(g_list, LB_ADDSTRING, 0, (LPARAM)line);
    shown++;
  }
  SendMessageA(g_list, LB_SETHORIZONTALEXTENT, (WPARAM)900, 0);
  {
    char title[Z7X_PATH_MAX + 64];
    char cnt[24];
    zx_strcpy(title, sizeof(title), "7zx - ");
    zx_strcat(title, sizeof(title), zx_path_base(g_arc));
    zx_strcat(title, sizeof(title), "  (");
    u64_str(g_treeOk ? shown : n, cnt);
    zx_strcat(title, sizeof(title), cnt);
    zx_strcat(title, sizeof(title), g_treeOk ? " items in this folder)" : " items)");
    SetWindowTextA(g_main, title);
  }
  /* the list box keeps a snapshot so a selection can be mapped back to a name */
  if (arr) {
    unsigned k = 0;
    g_view = arr;
    g_viewIdx = (unsigned *)zx_alloc(sizeof(unsigned) * (n ? n : 1));
    for (i = 0; i < n; i++) {
      if (g_treeOk) {
        if (!in_dir(arr[i].name, g_curDir)) continue;
        if (!leaf_of(arr[i].name)[0]) continue;
      }
      if (g_viewIdx && k < n) g_viewIdx[k++] = i;
    }
    g_viewShown = g_viewIdx ? k : 0;
  }
}

/* ----------------------------------------------------------------- actions */
static void open_archive_path(const char *path)
{
  char msg[Z7X_PATH_MAX + 64];
  zx_strcpy(g_arc, sizeof(g_arc), path);
  SetWindowTextA(g_path, g_arc);
  zx_strcpy(msg, sizeof(msg), "Opened: ");
  zx_strcat(msg, sizeof(msg), g_arc);
  zx_strcat(msg, sizeof(msg), "\r\n");
  log_append(msg, 0);
  g_treeDirty = 1;
  refresh_list();
  EnableWindow(g_btnExtract, TRUE);
  EnableWindow(g_btnAdd, TRUE);
  EnableWindow(g_btnTest, TRUE);
  /* make sure the new contents reach the screen even if the window was
   * created while it was still being mapped */
  RedrawWindow(g_main, NULL, NULL,
               RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

static void do_open_dialog(void)
{
  OPENFILENAMEA ofn;
  char file[Z7X_PATH_MAX];

  file[0] = 0;
  zx_memset(&ofn, 0, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = g_main;
  ofn.lpstrFilter = "7z archives (*.7z)\0*.7z\0All files (*.*)\0*.*\0\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = sizeof(file);
  ofn.lpstrTitle = "Open 7z archive";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
  if (GetOpenFileNameA(&ofn)) open_archive_path(file);
}

static void do_save_dialog(void)
{
  OPENFILENAMEA ofn;
  char file[Z7X_PATH_MAX];

  file[0] = 0;
  zx_memset(&ofn, 0, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = g_main;
  ofn.lpstrFilter = "7z archives (*.7z)\0*.7z\0\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = sizeof(file);
  ofn.lpstrTitle = "Create 7z archive";
  ofn.lpstrDefExt = "7z";
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
  if (GetSaveFileNameA(&ofn)) open_archive_path(file);
}

/* pick a folder; returns 0 when cancelled. The shell32 call returns an
 * ITEMIDLIST, converted back to a path with SHGetPathFromIDListA. */
static int pick_folder(const char *title, char *out, size_t cap)
{
  BROWSEINFOA bi;
  LPITEMIDLIST id;
  int ok = 0;

  zx_memset(&bi, 0, sizeof(bi));
  bi.hwndOwner = g_main;
  bi.lpszTitle = title;
  bi.ulFlags = BIF_RETURNONLYFSDIRS;
  id = SHBrowseForFolderA(&bi);
  if (id) {
    if (SHGetPathFromIDListA(id, out)) ok = 1;
    /* the shell allocates this PIDL through its own allocator; releasing it
     * properly would drag in ole32, so one small block is left behind per
     * dialog rather than adding a DLL to the import table. */
  }
  (void)cap;
  return ok;
}

static void apply_password(void)
{
  char pass[128];
  pass[0] = 0;
  GetWindowTextA(g_pass, pass, sizeof(pass));
  if (pass[0]) zx7z_set_password(pass);
}

/* names of the rows the user selected, in list order */
static unsigned sel_names(char **out, unsigned max)
{
  unsigned row, got = 0;
  for (row = 0; row < g_viewShown && got < max; row++) {
    if (SendMessageA(g_list, LB_GETSEL, (WPARAM)row, 0) <= 0) continue;
    if (g_viewIdx[row] < 0xFFFFFFFFu) out[got++] = g_view[g_viewIdx[row]].name;
  }
  return got;
}

/* drag out: extract the selection into a temp folder, hand it to OLE */
static void start_drag(void)
{
  char **names, *tmpdir;
  unsigned n, i;
  ZxOptions opt;
  char temp[Z7X_PATH_MAX];

  if (!g_arc[0] || g_busy) return;
  names = (char **)zx_alloc(sizeof(char *) * 256);
  if (!names) return;
  n = sel_names(names, 256);
  if (!n) { zx_free(names); return; }
  tmpdir = (char *)zx_alloc(Z7X_PATH_MAX + 32);
  if (!tmpdir) { zx_free(names); return; }
  if (GetTempPathA((DWORD)sizeof(temp), temp) == 0) zx_strcpy(temp, sizeof(temp), ".\\");
  zx_strcpy(tmpdir, Z7X_PATH_MAX + 32, temp);
  zx_strcat(tmpdir, Z7X_PATH_MAX + 32, "7zx-drag");
  zx_mkdir(tmpdir);

  zx_options_init(&opt);
  opt.overwrite = 1;
  apply_password();
  busy_begin();
  if (zx_archive_read(g_arc, tmpdir, 'x', &opt, names, n) == 0) {
    char **files = (char **)zx_alloc(sizeof(char *) * n);
    if (files) {
      unsigned made = 0;
      for (i = 0; i < n; i++) {
        size_t len = zx_strlen(tmpdir) + zx_strlen(names[i]) + 2;
        char *full = (char *)zx_alloc(len);
        char *q;
        if (!full) continue;
        zx_strcpy(full, len, tmpdir);
        zx_strcat(full, len, "\\");
        zx_strcat(full, len, names[i]);
        for (q = full + zx_strlen(tmpdir) + 1; *q; q++) if (*q == '/') *q = '\\';
        files[made++] = full;
      }
      if (made) zx_ui_drag_files(g_main, (const char **)files, made);
      for (i = 0; i < made; i++) zx_free(files[i]);
      zx_free(files);
    }
  }
  busy_end();
  zx_free(tmpdir);
  zx_free(names);
}

static LRESULT CALLBACK list_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg) {
  case WM_LBUTTONDOWN:
    g_dragArmed = 1;
    g_dragFrom.x = (short)LOWORD(lp);
    g_dragFrom.y = (short)HIWORD(lp);
    break;
  case WM_LBUTTONUP:
    g_dragArmed = 0;
    break;
  case WM_MOUSEMOVE:
    if (g_dragArmed) {
      int dx = (short)LOWORD(lp) - g_dragFrom.x;
      int dy = (short)HIWORD(lp) - g_dragFrom.y;
      if (dx > 4 || dx < -4 || dy > 4 || dy < -4) {
        g_dragArmed = 0;
        start_drag();
        return 0;
      }
    }
    break;
  }
  return CallWindowProcA(g_listProc, hwnd, msg, wp, lp);
}

static void do_extract(void)
{
  ZxOptions opt;
  char dir[Z7X_PATH_MAX], stem[Z7X_PATH_MAX], msg[Z7X_PATH_MAX * 2 + 64];
  const char *base;
  size_t i, cut = 0;
  int rc;

  if (!g_arc[0]) return;

  /* default target: <archive dir>\<archive stem> */
  zx_strcpy(dir, sizeof(dir), g_arc);
  for (i = 0; dir[i]; i++)
    if (dir[i] == '\\' || dir[i] == '/') cut = i;
  if (cut) dir[cut] = 0; else dir[0] = '.', dir[1] = 0;
  base = zx_path_base(g_arc);
  zx_strcpy(stem, sizeof(stem), base);
  for (i = 0; stem[i]; i++)
    if (stem[i] == '.') { stem[i] = 0; break; }
  zx_path_join(dir, sizeof(dir), dir, stem);

  {
    char picked[Z7X_PATH_MAX];
    if (pick_folder("Extract to folder (Cancel = use the folder shown next)",
                    picked, sizeof(picked)))
      zx_strcpy(dir, sizeof(dir), picked);
  }

  zx_options_init(&opt);
  opt.overwrite = 1;
  apply_password();

  zx_strcpy(msg, sizeof(msg), "\r\nExtracting to ");
  zx_strcat(msg, sizeof(msg), dir);
  zx_strcat(msg, sizeof(msg), "\r\n");
  log_append(msg, 0);
  SetWindowTextA(g_status, "Extracting...");

  {
    char *sel[256];
    unsigned nsel = sel_names(sel, 256);
    if (nsel) {
      char num[24];
      u64_str(nsel, num);
      log_append("Selected items only: ", 0);
      log_append(num, 0);
      log_append("\r\n", 0);
    }
    busy_begin();
    rc = zx_archive_read(g_arc, dir, 'x', &opt, nsel ? sel : NULL, nsel);
    busy_end();
  }

  log_append(rc == 0 ? "\r\nExtract finished.\r\n" : "\r\nExtract finished with errors.\r\n", 0);
  SetWindowTextA(g_status, rc == 0 ? "Ready" : "Finished with errors");
}

static void do_test(void)
{
  ZxOptions opt;
  int rc;

  if (!g_arc[0]) return;
  zx_options_init(&opt);
  apply_password();
  log_append("\r\nTesting archive...\r\n", 0);
  SetWindowTextA(g_status, "Testing...");
  busy_begin();
  rc = zx_archive_read(g_arc, NULL, 't', &opt, NULL, 0);
  busy_end();
  SetWindowTextA(g_status, rc == 0 ? "Ready" : "Test failed");
}

static void do_add(void)
{
  ZxOptions opt;
  ZxItem *items = NULL;
  unsigned n = 0, cap = 0;
  char folder[Z7X_PATH_MAX], msg[Z7X_PATH_MAX * 2 + 64];
  int rc;

  if (!g_arc[0]) do_save_dialog();
  if (!g_arc[0]) return;
  if (!pick_folder("Add a folder to the archive", folder, sizeof(folder))) return;

  zx_options_init(&opt);
  if (!zx_cli_collect(folder, &items, &n, &cap, &opt)) {
    log_append("\r\nCannot collect the selected folder.\r\n", 0);
    if (items) zx_free(items);
    return;
  }
  zx_strcpy(msg, sizeof(msg), "\r\nAdding ");
  zx_strcat(msg, sizeof(msg), folder);
  zx_strcat(msg, sizeof(msg), " ...\r\n");
  log_append(msg, 0);
  SetWindowTextA(g_status, "Compressing...");

  busy_begin();
  rc = zx_exists(g_arc) ? zx_archive_update(g_arc, items, n, &opt)
                        : zx_archive_create(g_arc, items, n, &opt);
  busy_end();

  if (items) zx_free(items);
  log_append(rc == 0 ? "\r\nAdded.\r\n" : "\r\nAdd failed.\r\n", 0);
  SetWindowTextA(g_status, rc == 0 ? "Ready" : "Add failed");
  g_treeDirty = 1;
  refresh_list();
}

static void do_delete_selected(void)
{
  char *mask[256];
  unsigned nsel;
  ZxOptions opt;
  int rc;

  if (!g_arc[0]) return;
  nsel = sel_names(mask, 256);
  if (!nsel) return;
  zx_options_init(&opt);
  busy_begin();
  rc = zx_archive_delete(g_arc, mask, nsel, &opt);
  busy_end();
  log_append(rc == 0 ? "\r\nDeleted.\r\n" : "\r\nDelete failed.\r\n", 0);
  g_treeDirty = 1;
  refresh_list();
}

/* --------------------------------------------------------- status window */
static LRESULT CALLBACK status_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg) {
  case WM_ERASEBKGND:
    return 1;
  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc, bar;
    HBRUSH bg = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
    HBRUSH fg = CreateSolidBrush(GetSysColor(COLOR_HIGHLIGHT));
    char line[Z7X_PATH_MAX + 64];
    char num[32];
    HGDIOBJ oldFont, oldPen;
    HPEN pen;

    GetClientRect(hwnd, &rc);
    FillRect(dc, &rc, bg);
    pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW));
    oldPen = SelectObject(dc, pen);
    oldFont = SelectObject(dc, g_fontUI);

    bar = rc;
    bar.left = rc.right - 224;
    if (bar.left < 120) bar.left = 120;
    bar.right -= 6;
    bar.top += 6;
    bar.bottom -= 6;
    Rectangle(dc, bar.left, bar.top, bar.right, bar.bottom);
    if (g_progTotal) {
      RECT fill = bar;
      fill.left += 1;
      fill.top += 1;
      fill.bottom -= 1;
      if (g_progDone >= g_progTotal)
        fill.right -= 1;
      else
        fill.right = fill.left +
          (LONG)(((LONGLONG)(fill.right - fill.left) * (LONGLONG)g_progDone) /
                 (LONGLONG)g_progTotal);
      if (fill.right < fill.left) fill.right = fill.left;
      FillRect(dc, &fill, fg);
    }

    line[0] = 0;
    if (g_busy) {
      zx_strcpy(line, sizeof(line), " ");
      zx_strcat(line, sizeof(line), g_progItem);
      zx_strcat(line, sizeof(line), "   ");
      u64_str(g_progDone, num);
      zx_strcat(line, sizeof(line), num);
      zx_strcat(line, sizeof(line), " / ");
      u64_str(g_progTotal, num);
      zx_strcat(line, sizeof(line), num);
    } else {
      GetWindowTextA(hwnd, line, sizeof(line));
      if (!line[0]) zx_strcpy(line, sizeof(line), "Ready");
    }
    SetBkMode(dc, TRANSPARENT);
    rc.right = bar.left - 6;
    rc.left += 6;
    DrawTextA(dc, line, -1, &rc, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    SelectObject(dc, oldFont);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    DeleteObject(bg);
    DeleteObject(fg);
    EndPaint(hwnd, &ps);
    return 0;
  }
  }
  return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------- main window */
static void layout(HWND hwnd)
{
  RECT rc;
  int w, h, y, btnW = 96, btnH = 26, pad = 6, listH;

  GetClientRect(hwnd, &rc);
  w = rc.right - rc.left;
  h = rc.bottom - rc.top;

  MoveWindow(g_path, pad + 42, pad, w - pad * 2 - 42 - btnW * 2 - pad * 2, btnH, TRUE);
  MoveWindow(g_btnBrowse, w - pad - btnW * 2 - pad, pad, btnW, btnH, TRUE);
  MoveWindow(g_btnAdd, w - pad - btnW, pad, btnW, btnH, TRUE);

  y = pad + btnH + pad;
  MoveWindow(g_btnExtract, pad, y, btnW, btnH, TRUE);
  MoveWindow(g_btnTest, pad + btnW + pad, y, btnW, btnH, TRUE);
  MoveWindow(g_btnCancel, pad + (btnW + pad) * 2, y, btnW, btnH, TRUE);
  {
    int px = pad + (btnW + pad) * 3;
    MoveWindow(g_lblPass, px, y + 4, 58, 18, TRUE);
    MoveWindow(g_pass, px + 60, y, 170, btnH, TRUE);
  }

  y += btnH + pad;
  listH = (h - y - 96 - 24 - pad * 2);
  if (listH < 60) listH = 60;
  {
    int treeW = g_treeOk ? 210 : 0;
    int lx = pad;
    if (g_treeOk) {
      MoveWindow(g_tree, pad, y, treeW, listH, TRUE);
      lx = pad + treeW + pad;
    }
    MoveWindow(g_list, lx, y, w - pad - lx, listH, TRUE);
  }
  MoveWindow(g_log, pad, y + listH + pad, w - pad * 2,
             h - (y + listH + pad) - 24 - pad, TRUE);
  MoveWindow(g_status, 0, h - 24, w, 24, TRUE);
}

static HMENU build_menu(void)
{
  HMENU bar = CreateMenu();
  HMENU file = CreatePopupMenu();
  HMENU arch = CreatePopupMenu();
  HMENU help = CreatePopupMenu();

  AppendMenuA(file, MF_STRING, ID_OPEN, "&Open...\tCtrl+O");
  AppendMenuA(file, MF_STRING, ID_CLOSE, "&Close");
  AppendMenuA(file, MF_SEPARATOR, 0, NULL);
  AppendMenuA(file, MF_STRING, ID_EXIT, "E&xit");
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)file, "&File");

  AppendMenuA(arch, MF_STRING, ID_MENU_ADDF, "&Add folder...\tIns");
  AppendMenuA(arch, MF_STRING, ID_MENU_EXTR, "E&xtract...\tCtrl+E");
  AppendMenuA(arch, MF_STRING, ID_MENU_TEST, "&Test\tCtrl+T");
  AppendMenuA(arch, MF_SEPARATOR, 0, NULL);
  AppendMenuA(arch, MF_STRING, ID_MENU_DEL, "&Delete selected\tDel");
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)arch, "&Archive");

  AppendMenuA(help, MF_SEPARATOR, 0, NULL);
  AppendMenuA(help, MF_STRING, ID_MENU_REG, "&Install Explorer menu");
  AppendMenuA(help, MF_STRING, ID_MENU_UNREG, "&Remove Explorer menu");
  AppendMenuA(help, MF_SEPARATOR, 0, NULL);
  AppendMenuA(help, MF_STRING, ID_MENU_ABOUT, "&About 7zx");
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)help, "&Help");
  return bar;
}

static void create_children(HWND hwnd)
{
  g_path = CreateWindowA("STATIC", "Archive:", WS_CHILD | WS_VISIBLE | SS_LEFT,
                         0, 0, 60, 20, hwnd, (HMENU)ID_PATH, g_inst, NULL);
  g_lblPass = CreateWindowA("STATIC", "Password:", WS_CHILD | WS_VISIBLE | SS_LEFT,
                            0, 0, 56, 18, hwnd, (HMENU)ID_PASSLBL, g_inst, NULL);
  g_pass = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_PASSWORD |
                           WS_TABSTOP,
                           0, 0, 100, 20, hwnd, (HMENU)ID_PASS, g_inst, NULL);
  g_btnBrowse = CreateWindowA("BUTTON", "&Open...", WS_CHILD | WS_VISIBLE |
                              WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 24,
                              hwnd, (HMENU)ID_BROWSE, g_inst, NULL);
  g_btnAdd = CreateWindowA("BUTTON", "&Add...", WS_CHILD | WS_VISIBLE |
                           WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 24,
                           hwnd, (HMENU)ID_ADD, g_inst, NULL);
  g_btnExtract = CreateWindowA("BUTTON", "E&xtract", WS_CHILD | WS_VISIBLE |
                               WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED,
                               0, 0, 80, 24, hwnd, (HMENU)ID_EXTRACT, g_inst, NULL);
  g_btnTest = CreateWindowA("BUTTON", "&Test", WS_CHILD | WS_VISIBLE |
                            WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED,
                            0, 0, 80, 24, hwnd, (HMENU)ID_TEST, g_inst, NULL);
  g_btnCancel = CreateWindowA("BUTTON", "&Cancel", WS_CHILD | WS_VISIBLE |
                              WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED,
                              0, 0, 80, 24, hwnd, (HMENU)ID_CANCEL, g_inst, NULL);

  /* comctl32 is loaded at run time: a Win95 box without it still gets the
   * flat list, and the exe never imports a DLL that might be missing */
  {
    HMODULE cc = LoadLibraryA("comctl32.dll");
    if (cc) {
      void (*init)(void) = (void (*)(void))(void *)GetProcAddress(cc,
                                                    "InitCommonControls");
      if (init) init();
      g_tree = CreateWindowExA(WS_EX_CLIENTEDGE, "SysTreeView32", "",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                               TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT |
                               TVS_SHOWSELALWAYS,
                               0, 0, 200, 100, hwnd, (HMENU)ID_TREE, g_inst,
                               NULL);
      if (g_tree) {
        g_treeOk = 1;
        SendMessageA(g_tree, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
      }
    }
  }

  g_list = CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", "",
                           WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
                           LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | LBS_HASSTRINGS |
                           LBS_EXTENDEDSEL,
                           0, 0, 100, 100, hwnd, (HMENU)ID_LIST, g_inst, NULL);
  g_listProc = (WNDPROC)SetWindowLongA(g_list, GWL_WNDPROC, (LONG)list_proc);
  g_log = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                          WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
                          ES_READONLY | ES_AUTOVSCROLL,
                          0, 0, 100, 60, hwnd, (HMENU)ID_LOG, g_inst, NULL);
  g_status = CreateWindowA(STATUS_CLASS, "Ready",
                           WS_CHILD | WS_VISIBLE, 0, 0, 100, 20,
                           hwnd, (HMENU)ID_STATUS, g_inst, NULL);

  SendMessageA(g_list, WM_SETFONT, (WPARAM)g_fontFixed, TRUE);
  SendMessageA(g_log, WM_SETFONT, (WPARAM)g_fontFixed, TRUE);
  SendMessageA(g_path, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_pass, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_lblPass, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_btnBrowse, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_btnAdd, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_btnExtract, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_btnTest, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  SendMessageA(g_btnCancel, WM_SETFONT, (WPARAM)g_fontUI, TRUE);

  SendMessageA(g_log, EM_LIMITTEXT, (WPARAM)0x7FFFFFF0, 0);
  /* a hint line so the empty log is not a mystery */
  log_append("7zx - open a .7z archive, or drop one on this window.\r\n"
             "Extract writes into a folder next to the archive unless you pick one.\r\n", 0);
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg) {
  case WM_CREATE:
    TRACE("WM_CREATE");
    create_children(hwnd);
    TRACE(g_list ? "children ok" : "children FAILED");
    DragAcceptFiles(hwnd, TRUE);
    return 0;

  case WM_NOTIFY: {
    NMHDR *nm = (NMHDR *)lp;
    if (g_treeOk && nm && nm->hwndFrom == g_tree &&
        (nm->code == TVN_SELCHANGED || nm->code == TVN_SELCHANGEDA)) {
      NMTREEVIEWA *tv = (NMTREEVIEWA *)lp;
      if (!g_quiet && tv->itemNew.lParam >= 0 &&
          (unsigned)tv->itemNew.lParam < g_nNodes) {
        zx_strcpy(g_curDir, sizeof(g_curDir),
                  g_nodes[tv->itemNew.lParam].path);
        refresh_list();
      }
      return 0;
    }
    return 0;
  }

  case WM_SIZE:
    TRACE("WM_SIZE");
    if (g_list) layout(hwnd);
    return 0;

  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    HBRUSH bg = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
    GetClientRect(hwnd, &rc);
    FillRect(dc, &ps.rcPaint, bg);
    DeleteObject(bg);
    EndPaint(hwnd, &ps);
    return 0;
  }

  case WM_ERASEBKGND:
    return 1;                         /* painted in WM_PAINT */

  case WM_GETMINMAXINFO: {
    MINMAXINFO *mm = (MINMAXINFO *)lp;
    mm->ptMinTrackSize.x = 560;
    mm->ptMinTrackSize.y = 380;
    return 0;
  }

  case WM_DROPFILES: {
    HDROP drop = (HDROP)wp;
    char path[Z7X_PATH_MAX];
    UINT n = DragQueryFileA(drop, 0xFFFFFFFF, NULL, 0);
    if (n) {
      DragQueryFileA(drop, 0, path, sizeof(path));
      if (!g_busy) {
        if (g_arc[0]) log_append("\r\n(dropped a file onto an open archive: opening it instead)\r\n", 0);
        open_archive_path(path);
      }
    }
    DragFinish(drop);
    return 0;
  }

  case WM_COMMAND:
    switch (LOWORD(wp)) {
    case ID_OPEN:
    case ID_BROWSE:
      if (!g_busy) do_open_dialog();
      return 0;
    case ID_CLOSE:
      g_arc[0] = 0;
      g_curDir[0] = 0;
      tree_clear();
      g_treeDirty = 1;
      SetWindowTextA(g_path, "");
      SendMessageA(g_list, LB_RESETCONTENT, 0, 0);
      EnableWindow(g_btnExtract, FALSE);
      EnableWindow(g_btnAdd, FALSE);
      EnableWindow(g_btnTest, FALSE);
      SetWindowTextA(g_main, "7zx - 7-Zip engine for Windows 95 .. 11");
      return 0;
    case ID_EXIT:
      DestroyWindow(hwnd);
      return 0;
    case ID_ADD:
    case ID_MENU_ADDF:
      if (!g_busy) do_add();
      return 0;
    case ID_EXTRACT:
    case ID_MENU_EXTR:
      if (!g_busy) do_extract();
      return 0;
    case ID_TEST:
    case ID_MENU_TEST:
      if (!g_busy) do_test();
      return 0;
    case ID_MENU_DEL:
      if (!g_busy) do_delete_selected();
      return 0;
    case ID_CANCEL:
      if (g_busy) {
        g_cancelFlag = 1;
        SetWindowTextA(g_status, "Cancelling...");
      }
      return 0;
    case ID_MENU_REG:
      if (zx_shell_reg(0) == 0)
        MessageBoxA(hwnd, "The right-click menu is installed.\n"
                          "Right-click a .7z file or a folder to see it.",
                    "7zx", MB_OK | MB_ICONINFORMATION);
      else
        MessageBoxA(hwnd, "Could not write the registry.\n"
                          "7zxshellext.dll must sit next to 7zxui.exe.",
                    "7zx", MB_OK | MB_ICONERROR);
      return 0;
    case ID_MENU_UNREG:
      if (zx_shell_reg(1) == 0)
        MessageBoxA(hwnd, "The right-click menu was removed.", "7zx",
                    MB_OK | MB_ICONINFORMATION);
      return 0;
    case ID_MENU_ABOUT:
      MessageBoxA(hwnd,
                  "7zx - 7-Zip engine, Windows 95 .. 11\n\n"
                  "Same archive engine as 7zx.exe (LZMA SDK " Z7X_ENGINE_VERSION ").\n"
                  "Version " Z7X_VERSION_STRING " build " Z7X_BUILD_STR "\n\n"
                  "Plain user32 controls only: no comctl32, no CRT.",
                  "About 7zx", MB_OK | MB_ICONINFORMATION);
      return 0;
    }
    return 0;

  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------- entry */
int zx_ui_main(int argc, char **argv)
{
  WNDCLASSA wc;
  MSG msg;
  int x, y;

  if (argc > 1 && argv[1] && argv[1][0] && argv[1][0] != '-')
    zx_strcpy(g_startArc, sizeof(g_startArc), argv[1]);

  g_inst = GetModuleHandleA(NULL);
  zx_crc_init();
  zx_set_output_sink(log_append);
  zx_set_progress(on_progress);
  zx_set_cancel(on_cancel);

  g_fontUI = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
  g_fontFixed = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                            FIXED_PITCH | FF_MODERN, "Courier New");
  if (!g_fontFixed) g_fontFixed = g_fontUI;

  zx_memset(&wc, 0, sizeof(wc));
  wc.lpfnWndProc = status_proc;
  wc.hInstance = g_inst;
  wc.lpszClassName = STATUS_CLASS;
  wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
  RegisterClassA(&wc);

  zx_memset(&wc, 0, sizeof(wc));
  wc.lpfnWndProc = main_proc;
  wc.hInstance = g_inst;
  wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
  wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
  wc.hbrBackground = NULL;          /* see WM_PAINT */
  wc.lpszMenuName = NULL;
  wc.lpszClassName = "Z7xUiMain";
  if (!RegisterClassA(&wc)) return 2;

  x = CW_USEDEFAULT;
  y = CW_USEDEFAULT;
  g_main = CreateWindowExA(0, "Z7xUiMain", "7zx - 7-Zip engine for Windows 95 .. 11",
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           x, y, 820, 560, NULL, build_menu(), g_inst, NULL);
  TRACE(g_main ? "main window created" : "main window FAILED");
  if (!g_main) return 2;

  ShowWindow(g_main, SW_SHOWNORMAL);
  UpdateWindow(g_main);
  SetWindowTextA(g_status, "Ready");
  if (g_startArc[0]) open_archive_path(g_startArc);

  while (GetMessageA(&msg, NULL, 0, 0) > 0) {
    if (!IsDialogMessageA(g_main, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
  }
  return 0;
}
