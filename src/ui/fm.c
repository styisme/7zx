/* fm.c -- 7zx graphical front end, laid out like the 7-Zip file manager
 *
 * Windows 95 rules that shape this file:
 *   - only user32 controls are linked statically (STATIC / BUTTON / EDIT /
 *     COMBOBOX / LISTBOX).  The report view (SysListView32) is loaded from
 *     comctl32 at run time; when the DLL is missing or too old the window
 *     falls back to a plain list box, so the exe never imports comctl32.
 *   - ANSI APIs only, no CRT: strings and numbers are handled by hand.
 *   - the archive engine is the same create.c / extract.c the console build
 *     uses; every other container goes through xfmt.c.
 *
 * Layout, top to bottom: menu bar, tool bar (Add/Extract/Test/Copy/Move/
 * Delete/Info), address row (Archive: <combo> ...), entry list, status strip.
 */
#include "../z7x.h"
#include "../version_gen.h"
#include "../xfmt.h"
#include "lang.h"

#define _WIN32_IE 0x0400
#define _WIN32_WINDOWS 0x0400
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>

#define IDC_LIST      3001
#define IDC_ADDR      3002
#define IDC_BROWSE    3003
#define IDC_STATUS    3004

#define IDB_ADD       3101
#define IDB_EXTRACT   3102
#define IDB_TEST      3103
#define IDB_COPY      3104
#define IDB_MOVE      3105
#define IDB_DELETE    3106
#define IDB_INFO      3107

#define IDM_OPEN      4001
#define IDM_CLOSE     4002
#define IDM_EXIT      4003
#define IDM_SELALL    4010
#define IDM_SELNONE   4011
#define IDM_SELINV    4012
#define IDM_DELETE    4013
#define IDM_PASS      4014
#define IDM_INFO      4015
#define IDM_REFRESH   4020
#define IDM_SORTNAME  4021
#define IDM_SORTSIZE  4022
#define IDM_SORTTIME  4023
#define IDM_BM_ADD    4030
#define IDM_BM_CLEAR  4031
#define IDM_BM_FIRST  4040    /* +n, n = 0..7 */
#define IDM_OPTIONS   4050
#define IDM_ABOUT     4051
#define IDM_REG       4052
#define IDM_UNREG     4053

#define IDO_TAB0      5001    /* +n */
#define IDO_LANGAUTO  5011
#define IDO_LANGZH    5012
#define IDO_LANGEN    5013
#define IDO_OK        5020
#define IDO_CANCEL    5021
#define IDO_APPLY     5022
#define IDO_PASS      5023
#define IDO_ASSOC     5024

#define STATUS_CLASS  "Z7xStatus"
#define OPT_CLASS     "Z7xOptions"
#define PAGE_CLASS    "Z7xPage"

#define BM_MAX 8

/* ------------------------------------------------------------------ state */
typedef struct {
  char name[Z7X_PATH_MAX];
  char disp[Z7X_PATH_MAX];
  U64  size, packed;
  U64  mtime;
  U32  attrib;
  U32  crc;
  int  is_dir;                  /* 1 folder, 2 the ".." pseudo entry */
  int  has_packed;
} Row;

static HINSTANCE g_inst;
static HWND g_main, g_list, g_addr, g_browse, g_status;
static HWND g_tb[7];
static HFONT g_fontUI, g_fontList;
static const char *g_T[S_COUNT];     /* the active, code page mapped table */
static char g_pool[16384];           /* backs the converted Chinese strings */
static int g_zh;

static int  g_useLV;
static WNDPROC g_listProc;

static char g_arc[Z7X_PATH_MAX];
static int  g_is7z;
static char g_curDir[Z7X_PATH_MAX];
static char g_pass[128];

static Row *g_rows;
static unsigned g_nRows;
static unsigned *g_view;
static unsigned g_nView;

static int  g_busy;
static volatile int g_cancelFlag;
static unsigned g_progDone, g_progTotal;
static int  g_sortMode;

static POINT g_dragFrom;
static int   g_dragArmed;

static HWND g_opt, g_page[7];
static int  g_optLang;

static void update_title(void);
static int detect_lang(void);
static void lang_set(int zh);
static void rebuild_ui(HWND hwnd);
static void rebuild_fonts(void);
static void refresh_view(void);
static void layout(HWND hwnd);
static void show_options(HWND owner);

/* ------------------------------------------------------------ tiny string */
static size_t s_len(const char *s) { return zx_strlen(s); }

static int s_eq_ci(const char *a, const char *b)
{
  for (;; a++, b++) {
    char x = *a, y = *b;
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return 0;
    if (!x) return 1;
  }
}

static int s_cmp_ci(const char *a, const char *b)
{
  for (;;) {
    char x = *a++, y = *b++;
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return x < y ? -1 : 1;
    if (!x) return 0;
  }
}

static int s_starts_ci(const char *s, const char *pre)
{
  while (*pre) {
    char x = *s++, y = *pre++;
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return 0;
  }
  return 1;
}

static void u64_str(U64 v, char *buf)
{
  char tmp[24];
  int i = 0, k = 0;
  if (!v) { buf[0] = '0'; buf[1] = 0; return; }
  while (v && i < 23) { tmp[i++] = (char)('0' + (int)(v % 10)); v /= 10; }
  while (i) buf[k++] = tmp[--i];
  buf[k] = 0;
}

static void u64_grouped(U64 v, char *buf)
{
  char raw[24];
  size_t n, i, o = 0;
  u64_str(v, raw);
  n = s_len(raw);
  for (i = 0; i < n; i++) {
    buf[o++] = raw[i];
    if ((n - i - 1) % 3 == 0 && i + 1 < n) buf[o++] = ',';
  }
  buf[o] = 0;
}

static int last_sep(const char *s)
{
  int last = -1, i;
  for (i = 0; s[i]; i++) if (s[i] == '\\' || s[i] == '/') last = i;
  return last;
}

static const char *leaf_of(const char *name)
{
  int k = last_sep(name);
  return k < 0 ? name : name + k + 1;
}

static void parent_of(const char *name, char *out, size_t cap)
{
  int k = last_sep(name), i;
  if (k <= 0) { out[0] = 0; return; }
  for (i = 0; i < k && (size_t)i + 1 < cap; i++) out[i] = name[i];
  out[i] = 0;
}

static int in_dir(const char *name, const char *dir)
{
  size_t dl = s_len(dir);
  if (!dl) return last_sep(name) < 0;
  if (!s_starts_ci(name, dir)) return 0;
  if (name[dl] != '\\' && name[dl] != '/') return 0;
  return last_sep(name) == (int)dl;
}

static void fmt_time(U64 ft, char *out)
{
  FILETIME f, loc;
  SYSTEMTIME st;
  out[0] = 0;
  if (!ft) return;
  f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
  f.dwHighDateTime = (DWORD)(ft >> 32);
  if (!FileTimeToLocalFileTime(&f, &loc)) return;
  if (!FileTimeToSystemTime(&loc, &st)) return;
  wsprintfA(out, "%04d-%02d-%02d %02d:%02d", (int)st.wYear, (int)st.wMonth,
            (int)st.wDay, (int)st.wHour, (int)st.wMinute);
}

static void fmt_attr(U32 attrib, int is_dir, char *out)
{
  out[0] = is_dir ? 'D' : '.';
  out[1] = '.';
  out[2] = (attrib & 0x10) ? 'D' : '.';
  out[3] = (attrib & 0x20) ? 'A' : '.';
  out[4] = (attrib & 0x02) ? 'H' : '.';
  out[5] = (attrib & 0x04) ? 'S' : '.';
  out[6] = (attrib & 0x01) ? 'R' : '.';
  out[7] = 0;
}

/* --------------------------------------------------------------- registry */
static HKEY reg_open(void)
{
  HKEY k = NULL;
  if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\7zx", 0, NULL, 0,
                      KEY_ALL_ACCESS, NULL, &k, NULL) != ERROR_SUCCESS)
    return NULL;
  return k;
}

static DWORD reg_get_dword(const char *name, DWORD def)
{
  HKEY k = reg_open();
  DWORD v = def, len = sizeof(v), type = 0;
  if (!k) return def;
  if (RegQueryValueExA(k, name, NULL, &type, (LPBYTE)&v, &len) != ERROR_SUCCESS)
    v = def;
  RegCloseKey(k);
  return v;
}

static void reg_set_dword(const char *name, DWORD v)
{
  HKEY k = reg_open();
  if (!k) return;
  RegSetValueExA(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
  RegCloseKey(k);
}

static void reg_set_str(const char *name, const char *s)
{
  HKEY k = reg_open();
  if (!k) return;
  if (s && s[0])
    RegSetValueExA(k, name, 0, REG_SZ, (const BYTE *)s, (DWORD)s_len(s) + 1);
  else
    RegDeleteValueA(k, name);
  RegCloseKey(k);
}

static void reg_get_str(const char *name, char *out, DWORD cap)
{
  HKEY k = reg_open();
  DWORD len = cap, type = 0;
  out[0] = 0;
  if (!k) return;
  if (RegQueryValueExA(k, name, NULL, &type, (LPBYTE)out, &len) != ERROR_SUCCESS)
    out[0] = 0;
  RegCloseKey(k);
}

/* ---------------------------------------------------------- status window */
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
    HGDIOBJ oldFont;
    char num[32], num2[32], line[256];

    GetClientRect(hwnd, &rc);
    FillRect(dc, &rc, bg);
    {
      HPEN pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW));
      HGDIOBJ old = SelectObject(dc, pen);
      MoveToEx(dc, rc.left, rc.top, NULL);
      LineTo(dc, rc.right, rc.top);
      SelectObject(dc, old);
      DeleteObject(pen);
    }
    SetBkMode(dc, TRANSPARENT);
    oldFont = SelectObject(dc, g_fontUI);
    if (g_busy) {
      int w = rc.right - rc.left - 170;
      if (w > 20) {
        bar.left = rc.left + 4;
        bar.right = bar.left + w;
        bar.top = rc.top + 5;
        bar.bottom = rc.bottom - 5;
        FrameRect(dc, &bar, (HBRUSH)GetStockObject(GRAY_BRUSH));
        InflateRect(&bar, -2, -2);
        if (g_progTotal) {
          U64 span = (U64)(bar.right - bar.left);
          int fill = (int)(span * g_progDone / g_progTotal);
          RECT f = bar;
          f.right = f.left + fill;
          FillRect(dc, &f, fg);
        }
        u64_str(g_progDone, num);
        u64_str(g_progTotal, num2);
        wsprintfA(line, "%s / %s", num, num2);
        bar.left = rc.left + 8 + w;
        bar.right = rc.right - 4;
        DrawTextA(dc, line, -1, &bar, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
      }
    } else {
      RECT r = rc;
      u64_str(g_nView, num);
      wsprintfA(line, "%s  |  %s %s", g_T[S_READY], num, g_T[S_ST_OBJ]);
      r.left += 6;
      DrawTextA(dc, line, -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    }
    SelectObject(dc, oldFont);
    DeleteObject(bg);
    DeleteObject(fg);
    EndPaint(hwnd, &ps);
    return 0;
  }
  }
  return DefWindowProcA(hwnd, msg, wp, lp);
}

/* --------------------------------------------------- engine progress hook */
static void on_progress(const char *item, unsigned done, unsigned total)
{
  MSG msg;
  (void)item;
  g_progDone = done;
  g_progTotal = total;
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
  while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
    if (!IsDialogMessageA(g_main, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
  }
}

static int on_cancel(void) { return g_cancelFlag; }

static void busy_begin(const char *what)
{
  int i;
  g_busy = 1;
  g_cancelFlag = 0;
  g_progDone = g_progTotal = 0;
  for (i = 0; i < 7; i++) EnableWindow(g_tb[i], FALSE);
  EnableWindow(g_browse, FALSE);
  SetWindowTextA(g_main, what);
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
}

static void busy_end(void)
{
  int i;
  g_busy = 0;
  g_progDone = g_progTotal = 0;
  for (i = 0; i < 7; i++) EnableWindow(g_tb[i], TRUE);
  EnableWindow(g_browse, TRUE);
  update_title();
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
}

/* --------------------------------------------------------------- the view */
static void view_add(const Row *r, unsigned idx)
{
  char sizeBuf[32], packedBuf[32], timeBuf[32], attrBuf[16];

  if (r->is_dir) sizeBuf[0] = 0;
  else u64_grouped(r->size, sizeBuf);
  if (r->is_dir) packedBuf[0] = 0;
  else if (r->has_packed) u64_grouped(r->packed, packedBuf);
  else { packedBuf[0] = '.'; packedBuf[1] = '.'; packedBuf[2] = '.'; packedBuf[3] = 0; }
  fmt_time(r->mtime, timeBuf);
  fmt_attr(r->attrib, r->is_dir, attrBuf);

  if (!g_useLV) {
    char buf[Z7X_PATH_MAX + 64];
    wsprintfA(buf, "%-40s %12s %12s %s", r->disp, sizeBuf, packedBuf, timeBuf);
    SendMessageA(g_list, LB_ADDSTRING, 0, (LPARAM)buf);
    if (g_view) g_view[g_nView] = idx;
    g_nView++;
    return;
  }
  {
    LVITEMA it;
    int line;
    zx_memset(&it, 0, sizeof(it));
    it.mask = LVIF_TEXT | LVIF_PARAM;
    it.iItem = (int)g_nView;
    it.pszText = (char *)r->disp;
    it.lParam = (LPARAM)idx;
    line = (int)SendMessageA(g_list, LVM_INSERTITEMA, 0, (LPARAM)&it);
    if (line >= 0) {
      it.iItem = line;
      it.iSubItem = 1; it.pszText = sizeBuf;
      SendMessageA(g_list, LVM_SETITEMTEXTA, 0, (LPARAM)&it);
      it.iSubItem = 2; it.pszText = packedBuf;
      SendMessageA(g_list, LVM_SETITEMTEXTA, 0, (LPARAM)&it);
      it.iSubItem = 3; it.pszText = timeBuf;
      SendMessageA(g_list, LVM_SETITEMTEXTA, 0, (LPARAM)&it);
      it.iSubItem = 4; it.pszText = attrBuf;
      SendMessageA(g_list, LVM_SETITEMTEXTA, 0, (LPARAM)&it);
    }
    if (g_view) g_view[g_nView] = idx;
    g_nView++;
  }
}

static int load_rows(void)
{
  unsigned i, n = 0;
  ZxEntry *arr = NULL;
  XArc *a;

  if (g_rows) { zx_free(g_rows); g_rows = NULL; }
  g_nRows = 0;
  if (!g_arc[0]) return 0;

  if (g_is7z) {
    if (zx_archive_list(g_arc, NULL, &arr, &n) != 0) return 2;
    if (n) {
      g_rows = (Row *)zx_alloc(sizeof(Row) * n);
      if (!g_rows) { zx_free(arr); return 2; }
      for (i = 0; i < n; i++) {
        Row *r = &g_rows[i];
        zx_memset(r, 0, sizeof(*r));
        zx_strcpy(r->name, sizeof(r->name), arr[i].name);
        zx_strcpy(r->disp, sizeof(r->disp), arr[i].name);
        r->size = arr[i].size;
        r->packed = arr[i].packed;
        r->has_packed = arr[i].has_packed ? 1 : 0;
        r->mtime = arr[i].mtime;
        r->attrib = arr[i].attrib;
        r->is_dir = arr[i].is_dir ? 1 : 0;
      }
      g_nRows = n;
    }
    if (arr) zx_free(arr);
    return 0;
  }

  a = xf_open(g_arc, g_pass[0] ? g_pass : NULL);
  if (!a) return 2;
  if (xf_error(a)[0] && xf_count(a) == 0) { xf_close(a); return 2; }
  n = xf_count(a);
  if (n) {
    g_rows = (Row *)zx_alloc(sizeof(Row) * n);
    if (g_rows) {
      for (i = 0; i < n; i++) {
        const XEntry *e = xf_entry(a, i);
        Row *r = &g_rows[i];
        zx_memset(r, 0, sizeof(*r));
        if (!e) continue;
        zx_strcpy(r->name, sizeof(r->name), e->name);
        zx_strcpy(r->disp, sizeof(r->disp), e->name);
        r->size = e->size;
        r->packed = e->packed;
        r->has_packed = e->size ? 1 : 0;
        r->mtime = e->mtime;
        r->attrib = e->attrib;
        r->is_dir = e->is_dir ? 1 : 0;
        r->crc = e->crc;
      }
      g_nRows = n;
    }
  }
  xf_close(a);
  return g_rows ? 0 : 2;
}

static int row_cmp(unsigned ia, unsigned ib)
{
  const Row *a = &g_rows[ia], *b = &g_rows[ib];
  if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
  if (g_sortMode == 1 && a->size != b->size) return a->size > b->size ? -1 : 1;
  if (g_sortMode == 2 && a->mtime != b->mtime) return a->mtime > b->mtime ? -1 : 1;
  return s_cmp_ci(a->disp, b->disp);
}

static void sort_view(unsigned *v, unsigned n)
{
  unsigned i, j;
  for (i = 1; i < n; i++) {
    unsigned key = v[i];
    for (j = i; j > 0 && row_cmp(v[j - 1], key) > 0; j--) v[j] = v[j - 1];
    v[j] = key;
  }
}

static void update_title(void)
{
  char title[Z7X_PATH_MAX + 160];
  if (!g_arc[0]) { SetWindowTextA(g_main, g_T[S_APPTITLE]); return; }
  zx_strcpy(title, sizeof(title), "7zx - ");
  zx_strcat(title, sizeof(title), zx_path_base(g_arc));
  if (g_curDir[0]) {
    zx_strcat(title, sizeof(title), "\\");
    zx_strcat(title, sizeof(title), g_curDir);
  }
  SetWindowTextA(g_main, title);
}

static void refresh_view(void)
{
  unsigned i, k = 0;
  unsigned *tmp;

  if (!g_list) return;
  if (g_useLV) SendMessageA(g_list, LVM_DELETEALLITEMS, 0, 0);
  else SendMessageA(g_list, LB_RESETCONTENT, 0, 0);
  g_nView = 0;
  if (g_view) { zx_free(g_view); g_view = NULL; }
  if (!g_arc[0]) { update_title(); return; }

  g_view = (unsigned *)zx_alloc(sizeof(unsigned) * (g_nRows + 2));
  if (!g_view) return;

  if (g_curDir[0]) {
    Row up;
    zx_memset(&up, 0, sizeof(up));
    zx_strcpy(up.disp, sizeof(up.disp), "..");
    up.is_dir = 2;
    view_add(&up, 0xFFFFFFFFu);
  }

  tmp = (unsigned *)zx_alloc(sizeof(unsigned) * (g_nRows + 1));
  if (!tmp) { update_title(); return; }
  for (i = 0; i < g_nRows; i++) {
    Row *r = &g_rows[i];
    if (!in_dir(r->name, g_curDir)) continue;
    if (!leaf_of(r->name)[0]) continue;
    tmp[k++] = i;
  }
  sort_view(tmp, k);
  for (i = 0; i < k; i++) {
    Row *r = &g_rows[tmp[i]];
    zx_strcpy(r->disp, sizeof(r->disp), leaf_of(r->name));
    view_add(r, tmp[i]);
  }
  zx_free(tmp);
  update_title();
  InvalidateRect(g_status, NULL, FALSE);
}

/* --------------------------------------------------------------- the list */
static unsigned selected_names(char **out, unsigned max)
{
  unsigned got = 0;
  if (!g_list || !g_arc[0]) return 0;
  if (g_useLV) {
    unsigned i = (unsigned)SendMessageA(g_list, LVM_GETNEXTITEM, (WPARAM)-1,
                                        LVNI_SELECTED);
    while (i != 0xFFFFFFFFu && got < max) {
      LVITEMA it;
      zx_memset(&it, 0, sizeof(it));
      it.mask = LVIF_PARAM;
      it.iItem = (int)i;
      if (SendMessageA(g_list, LVM_GETITEMA, 0, (LPARAM)&it)) {
        unsigned idx = (unsigned)it.lParam;
        if (idx != 0xFFFFFFFFu && idx < g_nRows) out[got++] = g_rows[idx].name;
      }
      i = (unsigned)SendMessageA(g_list, LVM_GETNEXTITEM, (WPARAM)i,
                                 LVNI_SELECTED);
    }
  } else {
    int count = (int)SendMessageA(g_list, LB_GETSELCOUNT, 0, 0);
    if (count > 0) {
      int *items = (int *)zx_alloc(sizeof(int) * (size_t)count);
      if (items) {
        int goti = (int)SendMessageA(g_list, LB_GETSELITEMS, (WPARAM)count,
                                     (LPARAM)items);
        int k;
        for (k = 0; k < goti && got < max; k++) {
          int row = items[k];
          if (row >= 0 && (unsigned)row < g_nView && g_view[row] != 0xFFFFFFFFu)
            out[got++] = g_rows[g_view[row]].name;
        }
        zx_free(items);
      }
    }
  }
  return got;
}

static void select_all(int mode)
{
  unsigned i;
  if (!g_list) return;
  for (i = 0; i < g_nView; i++) {
    if (g_view[i] == 0xFFFFFFFFu) continue;
    if (g_useLV) {
      LVITEMA it;
      int on;
      zx_memset(&it, 0, sizeof(it));
      it.stateMask = LVIS_SELECTED;
      if (mode == -1)
        on = ((int)SendMessageA(g_list, LVM_GETITEMSTATE, (WPARAM)i,
                                LVIS_SELECTED)) ? 0 : 1;
      else
        on = mode;
      it.state = on ? LVIS_SELECTED : 0;
      SendMessageA(g_list, LVM_SETITEMSTATE, (WPARAM)i, (LPARAM)&it);
    } else {
      int on = mode;
      if (mode == -1)
        on = ((int)SendMessageA(g_list, LB_GETSEL, (WPARAM)i, 0)) ? 0 : 1;
      SendMessageA(g_list, LB_SETSEL, (WPARAM)on, (LPARAM)i);
    }
  }
  if (g_status) InvalidateRect(g_status, NULL, FALSE);
}

/* --------------------------------------------------------------- actions */
static int ask_folder(const char *title, char *out, size_t cap)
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
  }
  (void)cap;
  return ok;
}

static void open_archive(const char *path)
{
  ZxFile f;
  unsigned char sig[6];
  U32 got;

  zx_strcpy(g_arc, sizeof(g_arc), path);
  g_curDir[0] = 0;
  g_is7z = 0;
  if (zx_open_read(&f, path)) {
    got = zx_read(&f, sig, 6);
    zx_close(&f);
    if (got == 6 && sig[0] == '7' && sig[1] == 'z' && sig[2] == 0xBC &&
        sig[3] == 0xAF && sig[4] == 0x27 && sig[5] == 0x1C)
      g_is7z = 1;
  }
  if (load_rows() != 0) {
    MessageBoxA(g_main, g_T[S_ERR_HEADER], g_T[S_APPNAME], MB_ICONWARNING);
    g_arc[0] = 0;
  }
  refresh_view();
  update_title();
  SetWindowTextA(g_addr, g_arc);
}

/* OPENFILENAME wants "description\0pattern\0...\0\0".  The translated
 * tables only carry the description, so the pattern pairs are appended here. */
static const char *build_filter(void)
{
  static char f[1024];
  static const char pat[] =
      "*.7z;*.zip;*.tar;*.gz;*.tgz;*.bz2;*.tbz;*.tbz2;*.xz;*.txz;*.lzma;"
      "*.iso;*.001;*.cpio;*.z";
  size_t k = 0;
  const char *a = g_T[S_D_FILTER], *b = g_T[S_D_FILTER_ALL];

  while (a && *a && k + 1 < sizeof(f)) f[k++] = *a++;
  f[k++] = 0;
  { const char *q = pat; while (*q && k + 1 < sizeof(f)) f[k++] = *q++; }
  f[k++] = 0;
  while (b && *b && k + 1 < sizeof(f)) f[k++] = *b++;
  f[k++] = 0;
  { const char *q = "*.*"; while (*q && k + 1 < sizeof(f)) f[k++] = *q++; }
  f[k++] = 0;
  f[k] = 0;
  return f;
}

static void do_open_dialog(void)
{
  OPENFILENAMEA ofn;
  char file[Z7X_PATH_MAX];
  file[0] = 0;
  zx_memset(&ofn, 0, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = g_main;
  ofn.lpstrFilter = build_filter();
  ofn.lpstrFile = file;
  ofn.nMaxFile = sizeof(file);
  ofn.lpstrTitle = g_T[S_D_OPEN_TITLE];
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
  if (GetOpenFileNameA(&ofn)) open_archive(file);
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
  ofn.lpstrTitle = g_T[S_D_SAVE_TITLE];
  ofn.lpstrDefExt = "7z";
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
  if (GetSaveFileNameA(&ofn)) open_archive(file);
}

static void default_target(char *out, size_t cap)
{
  char dir[Z7X_PATH_MAX], stem[Z7X_PATH_MAX];
  const char *base;
  size_t i;
  int cut = -1;

  zx_strcpy(dir, sizeof(dir), g_arc);
  for (i = 0; dir[i]; i++) if (dir[i] == '\\' || dir[i] == '/') cut = (int)i;
  if (cut > 0) dir[cut] = 0; else zx_strcpy(dir, sizeof(dir), ".");
  base = zx_path_base(g_arc);
  zx_strcpy(stem, sizeof(stem), base);
  for (i = 0; stem[i]; i++) if (stem[i] == '.') { stem[i] = 0; break; }
  zx_path_join(dir, sizeof(dir), dir, stem);
  zx_strcpy(out, cap, dir);
}

static int extract_to(const char *dir, char **masks, unsigned n)
{
  ZxOptions opt;
  zx_options_init(&opt);
  opt.overwrite = 1;
  if (g_pass[0]) zx7z_set_password(g_pass);
  if (g_is7z)
    return zx_archive_read(g_arc, dir, 'x', &opt, masks, n) == 0 ? 0 : 2;
  return xf_ui_extract(g_arc, dir, masks, n);
}

static void do_extract(void)
{
  char dir[Z7X_PATH_MAX];
  char *sel[256];
  unsigned nsel;
  int rc;

  if (!g_arc[0]) {
    MessageBoxA(g_main, g_T[S_ERR_NOARC], g_T[S_APPNAME], MB_ICONINFORMATION);
    return;
  }
  default_target(dir, sizeof(dir));
  if (!ask_folder(g_T[S_D_FOLDER_EXTRACT], dir, sizeof(dir))) return;
  nsel = selected_names(sel, 256);
  busy_begin(g_T[S_JOB_EXTRACT]);
  rc = extract_to(dir, nsel ? sel : NULL, nsel);
  busy_end();
  if (rc != 0) MessageBoxA(g_main, g_T[S_JOB_FAIL], g_T[S_APPNAME], MB_ICONWARNING);
}

static void do_test(void)
{
  ZxOptions opt;
  int rc;
  if (!g_arc[0]) return;
  if (!g_is7z) {
    MessageBoxA(g_main, g_T[S_ERR_UNSUPPORTED], g_T[S_APPNAME], MB_ICONINFORMATION);
    return;
  }
  zx_options_init(&opt);
  if (g_pass[0]) zx7z_set_password(g_pass);
  busy_begin(g_T[S_JOB_TEST]);
  rc = zx_archive_read(g_arc, NULL, 't', &opt, NULL, 0) == 0 ? 0 : 2;
  busy_end();
  if (rc != 0) MessageBoxA(g_main, g_T[S_JOB_FAIL], g_T[S_APPNAME], MB_ICONWARNING);
}

static void do_add(void)
{
  ZxOptions opt;
  ZxItem *items = NULL;
  unsigned n = 0, cap = 0;
  char folder[Z7X_PATH_MAX];
  int rc;

  if (!g_arc[0]) do_save_dialog();
  if (!g_arc[0]) return;
  if (!ask_folder(g_T[S_D_FOLDER_ADD], folder, sizeof(folder))) return;

  zx_options_init(&opt);
  if (!zx_cli_collect(folder, &items, &n, &cap, &opt)) {
    if (items) zx_free(items);
    return;
  }
  busy_begin(g_T[S_JOB_ADD]);
  rc = zx_exists(g_arc) ? zx_archive_update(g_arc, items, n, &opt)
                        : zx_archive_create(g_arc, items, n, &opt);
  busy_end();
  if (items) zx_free(items);
  if (rc != 0) MessageBoxA(g_main, g_T[S_JOB_FAIL], g_T[S_APPNAME], MB_ICONWARNING);
  load_rows();
  refresh_view();
}

static void do_delete(void)
{
  char *sel[256];
  unsigned nsel;
  ZxOptions opt;
  char text[256], num[24];
  int rc;

  if (!g_arc[0]) return;
  if (!g_is7z) {
    MessageBoxA(g_main, g_T[S_ERR_UNSUPPORTED], g_T[S_APPNAME], MB_ICONINFORMATION);
    return;
  }
  nsel = selected_names(sel, 256);
  if (!nsel) return;
  u64_str(nsel, num);
  wsprintfA(text, g_T[S_ASK_DELETE], num);
  if (MessageBoxA(g_main, text, g_T[S_APPNAME],
                  MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
    return;
  zx_options_init(&opt);
  busy_begin(g_T[S_JOB_DELETE]);
  rc = zx_archive_delete(g_arc, sel, nsel, &opt);
  busy_end();
  if (rc != 0) MessageBoxA(g_main, g_T[S_JOB_FAIL], g_T[S_APPNAME], MB_ICONWARNING);
  load_rows();
  refresh_view();
}

static void do_info(void)
{
  char text[1024], n1[32], n2[32], n3[32];
  U64 total = 0, packed = 0;
  unsigned i;

  if (!g_arc[0]) return;
  for (i = 0; i < g_nRows; i++) {
    if (g_rows[i].is_dir) continue;
    total += g_rows[i].size;
    packed += g_rows[i].packed;
  }
  u64_str(g_nRows, n1);
  u64_grouped(total, n2);
  u64_grouped(packed, n3);
  wsprintfA(text, g_T[S_INFO_FMT], zx_path_base(g_arc), n1, n2, n3);
  MessageBoxA(g_main, text, g_T[S_INFO_TITLE], MB_ICONINFORMATION);
}

static void activate_row(unsigned idx)
{
  char target[Z7X_PATH_MAX];
  char *sel[1];
  int rc;

  if (idx == 0xFFFFFFFFu) {
    parent_of(g_curDir, target, sizeof(target));
    zx_strcpy(g_curDir, sizeof(g_curDir), target);
    refresh_view();
    return;
  }
  if (idx >= g_nRows || !g_rows) return;
  if (g_rows[idx].is_dir) {
    zx_strcpy(g_curDir, sizeof(g_curDir), g_rows[idx].name);
    refresh_view();
    return;
  }
  {
    char tmp[Z7X_PATH_MAX], leaf[Z7X_PATH_MAX], full[Z7X_PATH_MAX];
    DWORD n = GetTempPathA((DWORD)sizeof(tmp), tmp);
    if (!n) zx_strcpy(tmp, sizeof(tmp), ".\\");
    zx_strcat(tmp, sizeof(tmp), "7zx");
    zx_mkdir(tmp);
    zx_strcpy(leaf, sizeof(leaf), leaf_of(g_rows[idx].name));
    zx_path_join(full, sizeof(full), tmp, leaf);
    sel[0] = g_rows[idx].name;
    busy_begin(g_T[S_JOB_EXTRACT]);
    rc = extract_to(tmp, sel, 1);
    busy_end();
    if (rc == 0)
      ShellExecuteA(g_main, "open", full, NULL, NULL, SW_SHOWNORMAL);
    else
      MessageBoxA(g_main, g_T[S_JOB_FAIL], g_T[S_APPNAME], MB_ICONWARNING);
  }
}

static void start_drag(void)
{
  char *names[256];
  unsigned n, i, made = 0;
  char tmp[Z7X_PATH_MAX];

  if (!g_arc[0] || g_busy) return;
  n = selected_names(names, 256);
  if (!n) return;
  if (GetTempPathA((DWORD)sizeof(tmp), tmp) == 0) zx_strcpy(tmp, sizeof(tmp), ".\\");
  zx_strcat(tmp, sizeof(tmp), "7zx-drag");
  zx_mkdir(tmp);
  busy_begin(g_T[S_JOB_EXTRACT]);
  n = extract_to(tmp, names, n) == 0 ? n : 0;
  busy_end();
  if (n) {
    char *files[256];
    for (i = 0; i < n && made < 256; i++) {
      char full[Z7X_PATH_MAX];
      char *q;
      zx_strcpy(full, sizeof(full), tmp);
      zx_strcat(full, sizeof(full), "\\");
      zx_strcat(full, sizeof(full), names[i]);
      for (q = full + s_len(tmp) + 1; *q; q++) if (*q == '/') *q = '\\';
      files[made] = (char *)zx_alloc(s_len(full) + 1);
      if (!files[made]) continue;
      zx_strcpy(files[made], s_len(full) + 1, full);
      made++;
    }
    if (made) zx_ui_drag_files(g_main, (const char **)files, made);
    while (made) zx_free(files[--made]);
  }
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

/* ------------------------------------------------------------- bookmarks */
static void bookmark_add(void)
{
  int i;
  char name[32], cur[Z7X_PATH_MAX];
  if (!g_arc[0]) return;
  for (i = 0; i < BM_MAX; i++) {
    wsprintfA(name, "Bm%d", i);
    reg_get_str(name, cur, sizeof(cur));
    if (!cur[0]) { reg_set_str(name, g_arc); break; }
  }
}

static void bookmarks_clear(void)
{
  int i;
  char name[32];
  for (i = 0; i < BM_MAX; i++) {
    wsprintfA(name, "Bm%d", i);
    reg_set_str(name, "");
  }
}

/* ------------------------------------------------------------ menu bar */
static HMENU build_menu(void)
{
  HMENU bar = CreateMenu();
  HMENU file = CreatePopupMenu();
  HMENU edit = CreatePopupMenu();
  HMENU view = CreatePopupMenu();
  HMENU bm = CreatePopupMenu();
  HMENU tools = CreatePopupMenu();
  HMENU help = CreatePopupMenu();
  int i, any = 0;

  AppendMenuA(file, MF_STRING, IDM_OPEN, g_T[S_OPEN]);
  AppendMenuA(file, MF_STRING, IDM_CLOSE, g_T[S_CLOSE]);
  AppendMenuA(file, MF_SEPARATOR, 0, NULL);
  AppendMenuA(file, MF_STRING, IDM_EXIT, g_T[S_EXIT]);
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)file, g_T[S_M_FILE]);

  AppendMenuA(edit, MF_STRING, IDM_SELALL, g_T[S_SELALL]);
  AppendMenuA(edit, MF_STRING, IDM_SELNONE, g_T[S_SELNONE]);
  AppendMenuA(edit, MF_STRING, IDM_SELINV, g_T[S_SELINV]);
  AppendMenuA(edit, MF_SEPARATOR, 0, NULL);
  AppendMenuA(edit, MF_STRING, IDM_DELETE, g_T[S_DELETE]);
  AppendMenuA(edit, MF_SEPARATOR, 0, NULL);
  AppendMenuA(edit, MF_STRING, IDM_PASS, g_T[S_PASSWORD]);
  AppendMenuA(edit, MF_STRING, IDM_INFO, g_T[S_INFO]);
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)edit, g_T[S_M_EDIT]);

  AppendMenuA(view, MF_STRING, IDM_REFRESH, g_T[S_REFRESH]);
  AppendMenuA(view, MF_SEPARATOR, 0, NULL);
  AppendMenuA(view, MF_STRING, IDM_SORTNAME, g_T[S_SORTNAME]);
  AppendMenuA(view, MF_STRING, IDM_SORTSIZE, g_T[S_SORTSIZE]);
  AppendMenuA(view, MF_STRING, IDM_SORTTIME, g_T[S_SORTTIME]);
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)view, g_T[S_M_VIEW]);

  for (i = 0; i < BM_MAX; i++) {
    char name[32], path[Z7X_PATH_MAX];
    wsprintfA(name, "Bm%d", i);
    reg_get_str(name, path, sizeof(path));
    if (path[0]) {
      AppendMenuA(bm, MF_STRING, IDM_BM_FIRST + i, zx_path_base(path));
      any = 1;
    }
  }
  if (any) AppendMenuA(bm, MF_SEPARATOR, 0, NULL);
  else AppendMenuA(bm, MF_STRING | MF_GRAYED, 0, g_T[S_BM_EMPTY]);
  AppendMenuA(bm, MF_STRING, IDM_BM_ADD, g_T[S_BM_ADD]);
  AppendMenuA(bm, MF_STRING, IDM_BM_CLEAR, g_T[S_BM_CLEAR]);
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)bm, g_T[S_M_BOOKMARK]);

  AppendMenuA(tools, MF_STRING, IDM_OPTIONS, g_T[S_OPTIONS]);
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)tools, g_T[S_M_TOOLS]);

  AppendMenuA(help, MF_STRING, IDM_ABOUT, g_T[S_ABOUT]);
  AppendMenuA(help, MF_SEPARATOR, 0, NULL);
  AppendMenuA(help, MF_STRING, IDM_REG, g_T[S_REG]);
  AppendMenuA(help, MF_STRING, IDM_UNREG, g_T[S_UNREG]);
  AppendMenuA(bar, MF_POPUP, (UINT_PTR)help, g_T[S_M_HELP]);
  return bar;
}

/* --------------------------------------------------------------- options */
static void opt_show_page(HWND dlg, int page)
{
  int i;
  HWND *tabs = (HWND *)GetPropA(dlg, "tabs");
  for (i = 0; i < 7; i++) {
    if (!g_page[i]) continue;
    ShowWindow(g_page[i], i == page ? SW_SHOW : SW_HIDE);
  }
  if (tabs) {
    for (i = 0; i < 6; i++)
      if (tabs[i])
        SendMessageA(tabs[i], BM_SETCHECK,
                     i == page ? BST_CHECKED : BST_UNCHECKED, 0);
  }
}

static void opt_apply(HWND dlg)
{
  int want = 0;
  HWND *r = (HWND *)GetPropA(dlg, "radio");
  char pass[128];

  if (r && r[0] && (int)SendMessageA(r[0], BM_GETCHECK, 0, 0) == BST_CHECKED) want = 0;
  if (r && r[1] && (int)SendMessageA(r[1], BM_GETCHECK, 0, 0) == BST_CHECKED) want = 2;
  if (r && r[2] && (int)SendMessageA(r[2], BM_GETCHECK, 0, 0) == BST_CHECKED) want = 3;

  pass[0] = 0;
  if (g_page[4]) {
    HWND e = GetDlgItem(g_page[4], IDO_PASS);
    if (e) GetWindowTextA(e, pass, sizeof(pass));
  }
  zx_strcpy(g_pass, sizeof(g_pass), pass);

  if (want != g_optLang) {
    int zh = want == 2 ? 1 : (want == 3 ? 0 : g_zh);
    g_optLang = want;
    reg_set_dword("Lang", (DWORD)want);
    if (want == 0) zh = detect_lang();
    if (zh != g_zh) {
      lang_set(zh);
      rebuild_fonts();
      rebuild_ui(g_main);
    }
  }
}

static LRESULT CALLBACK opt_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg) {
  case WM_COMMAND: {
    int id = LOWORD(wp);
    if (id >= IDO_TAB0 && id < IDO_TAB0 + 6) {
      opt_show_page(hwnd, id - IDO_TAB0);
      return 0;
    }
    if (id == IDO_OK || id == IDO_CANCEL) {
      opt_apply(hwnd);
      DestroyWindow(hwnd);
      return 0;
    }
    if (id == IDO_APPLY) {
      opt_apply(hwnd);
      return 0;
    }
    return 0;
  }
  case WM_CLOSE:
    opt_apply(hwnd);
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    g_opt = NULL;
    EnableWindow(g_main, TRUE);
    SetActiveWindow(g_main);
    return 0;
  }
  return DefWindowProcA(hwnd, msg, wp, lp);
}

static HWND mk_page(HWND dlg, int idx)
{
  HWND p = CreateWindowExA(0, PAGE_CLASS, "", WS_CHILD | WS_VISIBLE,
                           8, 40, 428, 172, dlg, NULL, g_inst, NULL);
  g_page[idx] = p;
  return p;
}

static void show_options(HWND owner)
{
  static int cls_done;
  HWND dlg, tabs[7];
  static HWND s_tabs[7], s_radio[3];
  static HBRUSH pageBrush;
  int i;
  static const int tabStr[6] = { S_O_TAB_SYS, S_O_TAB_7Z, S_O_TAB_FOLDER,
                                 S_O_TAB_EDITOR, S_O_TAB_SETTINGS,
                                 S_O_TAB_LANG };

  if (g_opt) { SetActiveWindow(g_opt); return; }

  if (!cls_done) {
    WNDCLASSA wc;
    zx_memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = opt_proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = OPT_CLASS;
    RegisterClassA(&wc);
    zx_memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = g_inst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = PAGE_CLASS;
    RegisterClassA(&wc);
    pageBrush = (HBRUSH)(COLOR_BTNFACE + 1);
    cls_done = 1;
  }
  (void)pageBrush;

  dlg = CreateWindowExA(WS_EX_DLGMODALFRAME, OPT_CLASS, g_T[S_O_TITLE],
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                        CW_USEDEFAULT, CW_USEDEFAULT, 460, 280,
                        owner, NULL, g_inst, NULL);
  if (!dlg) return;
  g_opt = dlg;

  for (i = 0; i < 6; i++) {
    tabs[i] = CreateWindowA("BUTTON", g_T[tabStr[i]],
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                            BS_AUTOCHECKBOX | BS_PUSHLIKE,
                            8 + i * 74, 8, 72, 22, dlg,
                            (HMENU)(UINT_PTR)(IDO_TAB0 + i), g_inst, NULL);
    SendMessageA(tabs[i], WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  }
  tabs[6] = NULL;
  SetPropA(dlg, "tabs", (HANDLE)s_tabs);
  for (i = 0; i < 7; i++) s_tabs[i] = tabs[i];

  /* page 0: system */
  {
    HWND p = mk_page(dlg, 0);
    HWND t = CreateWindowA("STATIC", g_T[S_O_HINT_SYS], WS_CHILD | WS_VISIBLE |
                           SS_LEFT, 10, 10, 400, 120, p, NULL, g_inst, NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  }
  /* page 1: 7-Zip (what this build opens) */
  {
    HWND p = mk_page(dlg, 1);
    HWND t = CreateWindowA("STATIC", g_T[S_O_ASSOC], WS_CHILD | WS_VISIBLE |
                           SS_LEFT, 10, 8, 400, 18, p, NULL, g_inst, NULL);
    HWND lb = CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", "",
                              WS_CHILD | WS_VISIBLE | WS_VSCROLL, 10, 28, 400,
                              80, p, (HMENU)IDO_ASSOC, g_inst, NULL);
    HWND t2 = CreateWindowA("STATIC", g_T[S_O_UNSUPPORTED],
                            WS_CHILD | WS_VISIBLE | SS_LEFT, 10, 114, 400, 50,
                            p, NULL, g_inst, NULL);
    static const char *exts[] = { "7z", "zip", "tar", "gz", "tgz", "bz2",
                                  "tbz", "tbz2", "bzip2", "xz", "txz", "lzma",
                                  "iso", "001", "cpio", "z", NULL };
    int k;
    SendMessageA(t, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    SendMessageA(t2, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    SendMessageA(lb, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    for (k = 0; exts[k]; k++) {
      char line[64];
      wsprintfA(line, "*.%s", exts[k]);
      SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)line);
    }
  }
  /* page 2: folders */
  {
    HWND p = mk_page(dlg, 2);
    HWND t = CreateWindowA("STATIC", g_T[S_O_HINT_FOLDER],
                           WS_CHILD | WS_VISIBLE | SS_LEFT, 10, 10, 400, 120,
                           p, NULL, g_inst, NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  }
  /* page 3: editor */
  {
    HWND p = mk_page(dlg, 3);
    HWND t = CreateWindowA("STATIC", g_T[S_O_EDITOR_PICK],
                           WS_CHILD | WS_VISIBLE | SS_LEFT, 10, 10, 400, 120,
                           p, NULL, g_inst, NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  }
  /* page 4: settings (password) */
  {
    HWND p = mk_page(dlg, 4);
    HWND t = CreateWindowA("STATIC", g_T[S_O_PASS], WS_CHILD | WS_VISIBLE |
                           SS_LEFT, 10, 10, 400, 18, p, NULL, g_inst, NULL);
    HWND e = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", g_pass,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             ES_AUTOHSCROLL | ES_PASSWORD, 10, 32, 240, 22, p,
                             (HMENU)IDO_PASS, g_inst, NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    SendMessageA(e, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  }
  /* page 5: language */
  {
    HWND p = mk_page(dlg, 5);
    HWND t = CreateWindowA("STATIC", g_T[S_O_LANG_LABEL],
                           WS_CHILD | WS_VISIBLE | SS_LEFT, 10, 10, 400, 18,
                           p, NULL, g_inst, NULL);
    s_radio[0] = CreateWindowA("BUTTON", g_T[S_O_LANG_AUTO],
                               WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON |
                               WS_GROUP, 20, 34, 380, 20, p,
                               (HMENU)IDO_LANGAUTO, g_inst, NULL);
    s_radio[1] = CreateWindowA("BUTTON", g_T[S_O_LANG_ZH],
                               WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON,
                               20, 58, 380, 20, p, (HMENU)IDO_LANGZH, g_inst,
                               NULL);
    s_radio[2] = CreateWindowA("BUTTON", g_T[S_O_LANG_EN],
                               WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON,
                               20, 82, 380, 20, p, (HMENU)IDO_LANGEN, g_inst,
                               NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    for (i = 0; i < 3; i++) SendMessageA(s_radio[i], WM_SETFONT,
                                         (WPARAM)g_fontUI, TRUE);
    SendMessageA(s_radio[0], BM_SETCHECK, g_optLang == 0 ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageA(s_radio[1], BM_SETCHECK, g_optLang == 2 ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageA(s_radio[2], BM_SETCHECK, g_optLang == 3 ? BST_CHECKED : BST_UNCHECKED, 0);
    SetPropA(dlg, "radio", (HANDLE)s_radio);
  }
  {
    HWND ok = CreateWindowA("BUTTON", g_T[S_OK_BTN], WS_CHILD | WS_VISIBLE |
                            WS_TABSTOP | BS_DEFPUSHBUTTON, 190, 220, 78, 24,
                            dlg, (HMENU)IDO_OK, g_inst, NULL);
    HWND cn = CreateWindowA("BUTTON", g_T[S_CANCEL_BTN], WS_CHILD | WS_VISIBLE |
                            WS_TABSTOP, 276, 220, 78, 24, dlg,
                            (HMENU)IDO_CANCEL, g_inst, NULL);
    HWND ap = CreateWindowA("BUTTON", g_T[S_O_APPLY], WS_CHILD | WS_VISIBLE |
                            WS_TABSTOP, 362, 220, 66, 24, dlg,
                            (HMENU)IDO_APPLY, g_inst, NULL);
    SendMessageA(ok, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    SendMessageA(cn, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
    SendMessageA(ap, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  }

  EnableWindow(owner, FALSE);
  ShowWindow(dlg, SW_SHOW);
  opt_show_page(dlg, 0);
}

/* --------------------------------------------------------------- layout */
static void layout(HWND hwnd)
{
  RECT rc;
  int pad = 4, w, h, y, x, i;
  static const int widths[7] = { 62, 62, 54, 54, 54, 54, 54 };

  GetClientRect(hwnd, &rc);
  w = rc.right - rc.left;
  h = rc.bottom - rc.top;

  y = pad;
  x = pad;
  for (i = 0; i < 7; i++) {
    MoveWindow(g_tb[i], x, y, widths[i], 26, TRUE);
    x += widths[i] + 2;
  }
  y += 26 + pad;

  MoveWindow(g_addr, pad, y, w - pad * 2 - 34, 22, TRUE);
  MoveWindow(g_browse, w - pad - 30, y, 30, 22, TRUE);
  y += 22 + pad;

  MoveWindow(g_list, pad, y, w - pad * 2, h - y - 22 - pad, TRUE);
  MoveWindow(g_status, 0, h - 22, w, 22, TRUE);
}

/* The menu bar and message boxes do not use a window font: they use the
 * system NONCLIENTMETRICS faces.  On a Chinese UI those faces must be a CJK
 * font with the GB2312 charset, otherwise every menu entry shows as a box. */
static void fix_system_faces(int zh)
{
  NONCLIENTMETRICSW ncm;
  static const WCHAR face_zh[] = { 0x5B8B, 0x4F53, 0 };   /* 宋体 */
  static const WCHAR face_en[] = { 'M', 'S', ' ', 'S', 'h', 'e', 'l', 'l',
                                   ' ', 'D', 'l', 'g', 0 };
  const WCHAR *face = zh ? face_zh : face_en;
  int i;

  zx_memset(&ncm, 0, sizeof(ncm));
  ncm.cbSize = sizeof(ncm);
  if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
    return;
  for (i = 0; i < 31 && face[i]; i++) ncm.lfMenuFont.lfFaceName[i] = face[i];
  ncm.lfMenuFont.lfFaceName[i] = 0;
  ncm.lfMenuFont.lfCharSet = (BYTE)(zh ? 134 : 0);
  for (i = 0; i < 31 && face[i]; i++) ncm.lfMessageFont.lfFaceName[i] = face[i];
  ncm.lfMessageFont.lfFaceName[i] = 0;
  ncm.lfMessageFont.lfCharSet = (BYTE)(zh ? 134 : 0);
  SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(ncm), &ncm,
                        SPIF_SENDCHANGE);
}

static void rebuild_fonts(void)
{
  if (g_fontUI) DeleteObject(g_fontUI);
  if (g_fontList) DeleteObject(g_fontList);
  g_fontUI = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, g_zh ? 134 : 0,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         DEFAULT_QUALITY, DEFAULT_PITCH, g_T[S_FONT_FACE]);
  g_fontList = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, g_zh ? 134 : 0,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           DEFAULT_QUALITY, DEFAULT_PITCH, g_T[S_FONT_FACE]);
  if (!g_fontUI) g_fontUI = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
  if (!g_fontList) g_fontList = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
  fix_system_faces(g_zh);
}

static void apply_fonts(void)
{
  int i;
  if (g_list) SendMessageA(g_list, WM_SETFONT, (WPARAM)g_fontList, TRUE);
  if (g_addr) SendMessageA(g_addr, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  if (g_status) SendMessageA(g_status, WM_SETFONT, (WPARAM)g_fontUI, TRUE);
  for (i = 0; i < 7; i++)
    if (g_tb[i]) SendMessageA(g_tb[i], WM_SETFONT, (WPARAM)g_fontUI, TRUE);
}

static void rebuild_ui(HWND hwnd)
{
  static const int ids[7] = { IDB_ADD, IDB_EXTRACT, IDB_TEST, IDB_COPY,
                              IDB_MOVE, IDB_DELETE, IDB_INFO };
  static const int strs[7] = { S_TB_ADD, S_TB_EXTRACT, S_TB_TEST, S_TB_COPY,
                               S_TB_MOVE, S_TB_DELETE, S_TB_INFO };
  HMENU bar = build_menu();
  int i;

  SetMenu(hwnd, bar);
  DrawMenuBar(hwnd);

  for (i = 0; i < 7; i++) {
    if (!g_tb[i])
      g_tb[i] = CreateWindowA("BUTTON", "", WS_CHILD | WS_VISIBLE |
                              WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 60, 26,
                              hwnd, (HMENU)(UINT_PTR)ids[i], g_inst, NULL);
    SetWindowTextA(g_tb[i], g_T[strs[i]]);
  }
  if (g_browse) SetWindowTextA(g_browse, g_T[S_BROWSE]);

  if (g_useLV) {
    LVCOLUMNA col;
    static const int hdr[5] = { S_COL_NAME, S_COL_SIZE, S_COL_PACKED,
                                S_COL_TIME, S_COL_ATTR };
    static const int cw[5] = { 220, 90, 90, 130, 80 };
    SendMessageA(g_list, LVM_DELETEALLITEMS, 0, 0);
    while (SendMessageA(g_list, LVM_DELETECOLUMN, 0, 0)) { }
    for (i = 0; i < 5; i++) {
      zx_memset(&col, 0, sizeof(col));
      col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
      col.pszText = (char *)g_T[hdr[i]];
      col.cx = cw[i];
      col.fmt = i ? LVCFMT_RIGHT : LVCFMT_LEFT;
      SendMessageA(g_list, LVM_INSERTCOLUMNA, (WPARAM)i, (LPARAM)&col);
    }
  }
  apply_fonts();
  layout(hwnd);
  refresh_view();
}

/* ------------------------------------------------------------ list create */
static int make_list(HWND hwnd)
{
  HMODULE cc = LoadLibraryA("comctl32.dll");
  if (cc) {
    BOOL (WINAPI *ice)(LPINITCOMMONCONTROLSEX) =
        (BOOL (WINAPI *)(LPINITCOMMONCONTROLSEX))(void *)
        GetProcAddress(cc, "InitCommonControlsEx");
    if (ice) {
      INITCOMMONCONTROLSEX icc;
      icc.dwSize = sizeof(icc);
      icc.dwICC = 0x00000001;              /* ICC_LISTVIEW_CLASSES */
      ice(&icc);
    }
    g_list = CreateWindowExA(WS_EX_CLIENTEDGE, "SysListView32", "",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT |
                             LVS_SHOWSELALWAYS, 0, 0, 100, 100, hwnd,
                             (HMENU)IDC_LIST, g_inst, NULL);
    if (g_list) {
      g_useLV = 1;
      SendMessageA(g_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, 0x00000020);
    }
  }
  if (!g_list) {
    g_list = CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", "",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
                             LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | LBS_HASSTRINGS |
                             LBS_EXTENDEDSEL, 0, 0, 100, 100, hwnd,
                             (HMENU)IDC_LIST, g_inst, NULL);
    g_useLV = 0;
  }
  if (!g_list) return 0;
  g_listProc = (WNDPROC)SetWindowLongA(g_list, GWL_WNDPROC, (LONG)list_proc);
  return 1;
}

/* ----------------------------------------------------------- main window */
static void on_command(HWND hwnd, int id)
{
  switch (id) {
  case IDM_OPEN: do_open_dialog(); break;
  case IDM_CLOSE:
    g_arc[0] = 0;
    g_curDir[0] = 0;
    if (g_rows) { zx_free(g_rows); g_rows = NULL; g_nRows = 0; }
    refresh_view();
    break;
  case IDM_EXIT: DestroyWindow(hwnd); break;
  case IDM_SELALL: select_all(1); break;
  case IDM_SELNONE: select_all(0); break;
  case IDM_SELINV: select_all(-1); break;
  case IDM_DELETE: do_delete(); break;
  case IDM_INFO: do_info(); break;
  case IDM_PASS: show_options(hwnd); break;
  case IDM_REFRESH:
    if (g_arc[0]) { load_rows(); refresh_view(); }
    break;
  case IDM_SORTNAME: g_sortMode = 0; refresh_view(); break;
  case IDM_SORTSIZE: g_sortMode = 1; refresh_view(); break;
  case IDM_SORTTIME: g_sortMode = 2; refresh_view(); break;
  case IDM_BM_ADD: bookmark_add(); break;
  case IDM_BM_CLEAR: bookmarks_clear(); break;
  case IDM_OPTIONS: show_options(hwnd); break;
  case IDM_ABOUT:
    MessageBoxA(hwnd, g_T[S_ABOUT_TEXT], g_T[S_ABOUT_TITLE],
                MB_ICONINFORMATION);
    break;
  case IDM_REG: zx_shell_reg(0); break;
  case IDM_UNREG: zx_shell_reg(1); break;
  case IDB_ADD: do_add(); break;
  case IDB_EXTRACT: do_extract(); break;
  case IDB_TEST: do_test(); break;
  case IDB_COPY: do_extract(); break;
  case IDB_MOVE: do_extract(); break;
  case IDB_DELETE: do_delete(); break;
  case IDB_INFO: do_info(); break;
  default:
    if (id >= IDM_BM_FIRST && id < IDM_BM_FIRST + BM_MAX) {
      char name[32], path[Z7X_PATH_MAX];
      wsprintfA(name, "Bm%d", id - IDM_BM_FIRST);
      reg_get_str(name, path, sizeof(path));
      if (path[0] && zx_exists(path)) open_archive(path);
    }
    break;
  }
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg) {
  case WM_CREATE:
    if (!make_list(hwnd)) return -1;
    g_addr = CreateWindowExA(WS_EX_CLIENTEDGE, "COMBOBOX", "",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL,
                             0, 0, 200, 180, hwnd, (HMENU)IDC_ADDR, g_inst,
                             NULL);
    g_browse = CreateWindowA("BUTTON", "...", WS_CHILD | WS_VISIBLE |
                             WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 30, 22, hwnd,
                             (HMENU)IDC_BROWSE, g_inst, NULL);
    g_status = CreateWindowA(STATUS_CLASS, "", WS_CHILD | WS_VISIBLE, 0, 0, 100,
                             22, hwnd, (HMENU)IDC_STATUS, g_inst, NULL);
    DragAcceptFiles(hwnd, TRUE);
    return 0;

  case WM_SIZE:
    layout(hwnd);
    return 0;

  case WM_COMMAND: {
    int id = LOWORD(wp);
    if (id == IDC_BROWSE) { do_open_dialog(); return 0; }
    if (id == IDC_ADDR && HIWORD(wp) == CBN_EDITCHANGE) return 0;
    on_command(hwnd, id);
    return 0;
  }

  case WM_NOTIFY: {
    NMHDR *nm = (NMHDR *)lp;
    if (nm && nm->hwndFrom == g_list && nm->code == NM_DBLCLK) {
      unsigned row = 0xFFFFFFFFu;
      LPNMITEMACTIVATE ia = (LPNMITEMACTIVATE)lp;
      if (g_useLV) {
        LVITEMA it;
        zx_memset(&it, 0, sizeof(it));
        it.mask = LVIF_PARAM;
        it.iItem = ia->iItem;
        if (ia->iItem >= 0 &&
            SendMessageA(g_list, LVM_GETITEMA, 0, (LPARAM)&it))
          row = (unsigned)it.lParam;
      }
      activate_row(row);
      return 0;
    }
    return 0;
  }

  case WM_DROPFILES: {
    HDROP drop = (HDROP)wp;
    char path[Z7X_PATH_MAX];
    if (DragQueryFileA(drop, 0, path, sizeof(path))) open_archive(path);
    DragFinish(drop);
    return 0;
  }

  case WM_CLOSE:
    DestroyWindow(hwnd);
    return 0;

  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcA(hwnd, msg, wp, lp);
}

/* --------------------------------------------------------------- start up */
/* Copy one language table into g_T, mapping UTF-8 to the ANSI code page.
 * On a Chinese Windows that code page is GBK, which is what the ANSI window
 * manager and the GB2312 font expect.  If the conversion is unavailable (very
 * old 9x kernel) the UTF-8 text is used unchanged rather than nothing. */
static void lang_set(int zh)
{
  const char *const *src = lang_table(zh);
  size_t used = 0;
  int i;

  g_zh = zh;
  for (i = 0; i < S_COUNT; i++) g_T[i] = src[i];
  if (!zh) return;

  for (i = 0; i < S_COUNT; i++) {
    const char *s8 = src[i];
    WCHAR wide[512];
    int wl, nl;
    char *dst;

    if (!s8[0]) continue;
    wl = MultiByteToWideChar(CP_UTF8, 0, s8, -1, NULL, 0);
    if (wl <= 0 || wl > 512) continue;
    if (MultiByteToWideChar(CP_UTF8, 0, s8, -1, wide, wl) <= 0) continue;
    nl = WideCharToMultiByte(CP_ACP, 0, wide, -1, NULL, 0, NULL, NULL);
    if (nl <= 0) continue;
    if (used + (size_t)nl > sizeof(g_pool)) break;
    dst = g_pool + used;
    if (WideCharToMultiByte(CP_ACP, 0, wide, -1, dst, nl, NULL, NULL) <= 0)
      continue;
    used += (size_t)nl;
    g_T[i] = dst;
  }
}

static int detect_lang(void)
{
  DWORD v = reg_get_dword("Lang", 0);
  if (v == 2) { g_optLang = 2; return 1; }
  if (v == 3) { g_optLang = 3; return 0; }
  g_optLang = 0;
  /* The window manager draws ANSI strings in the system code page, so a
   * Chinese UI is only meaningful when that page can carry GB2312. */
  if (GetACP() != 936) return 0;
  return ((GetSystemDefaultLangID() & 0xFF) == 0x04) ? 1 : 0;
}

int zx_ui_main(int argc, char **argv)
{
  WNDCLASSA wc;
  MSG msg;
  HWND hwnd;
  HANDLE mutex;
  static const char cls[] = "Z7xFileManager";

  mutex = CreateMutexA(NULL, TRUE, "7zx-file-manager");
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND old = FindWindowA(cls, NULL);
    if (old) { SetForegroundWindow(old); CloseHandle(mutex); return 0; }
  }

  g_inst = GetModuleHandleA(NULL);
  lang_set(detect_lang());

  zx_crc_init();
  zx_set_progress(on_progress);
  zx_set_cancel(on_cancel);

  zx_memset(&wc, 0, sizeof(wc));
  wc.lpfnWndProc = status_proc;
  wc.hInstance = g_inst;
  wc.hbrBackground = NULL;
  wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
  wc.lpszClassName = STATUS_CLASS;
  RegisterClassA(&wc);

  zx_memset(&wc, 0, sizeof(wc));
  wc.lpfnWndProc = main_proc;
  wc.hInstance = g_inst;
  wc.hIcon = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
  wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  wc.lpszClassName = cls;
  if (!RegisterClassA(&wc)) return 2;

  rebuild_fonts();
  hwnd = CreateWindowExA(0, cls, g_T[S_APPTITLE],
                         WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                         CW_USEDEFAULT, CW_USEDEFAULT, 820, 520,
                         NULL, NULL, g_inst, NULL);
  if (!hwnd) return 2;
  g_main = hwnd;

  rebuild_ui(hwnd);
  ShowWindow(hwnd, SW_SHOWNORMAL);
  UpdateWindow(hwnd);

  if (argc > 1 && argv[1] && argv[1][0] && argv[1][0] != '-')
    open_archive(argv[1]);

  while (GetMessageA(&msg, NULL, 0, 0) > 0) {
    if (!IsDialogMessageA(hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
  }
  if (mutex) CloseHandle(mutex);
  return 0;
}
