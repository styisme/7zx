/* shellext.c -- 7zx Explorer context menu handler (in-proc shell extension)
 *
 * Windows 95 .. 11.  Written in C against hand-built COM vtables because:
 *   - there is no CRT here (no msvcrt.dll on a bare Win95),
 *   - so no C++ virtual classes and no ATL/WIL.
 *
 * What it adds to the right-click menu:
 *   .7z file  ->  "Extract with 7zx here"      (7zx x file -y)
 *                 "Extract to <name>\"          (7zx x file -o<name>)
 *   folder    ->  "Add to <folder>.7z"          (7zx a <folder>.7z <folder>)
 *   any file  ->  "Add to <file>.7z"
 *
 * The handler never compresses or extracts inside Explorer: it starts
 * 7zx.exe next to this DLL, so a long job cannot freeze the shell.
 */
#include <stddef.h>
#include <windows.h>
#include <shlobj.h>

#define ZX_PATH 260
#define ZX_MAXSEL 64

/* {B7C1F0A2-9D31-4B6E-9E52-7A5C3F1D2B10} */
static const GUID g_clsid = {
  0xB7C1F0A2, 0x9D31, 0x4B6E,
  { 0x9E, 0x52, 0x7A, 0x5C, 0x3F, 0x1D, 0x2B, 0x10 }
};
/* the shell interface ids, spelled out so we need no uuid lib */
static const GUID g_iid_unknown = {
  0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 }
};
static const GUID g_iid_shellextinit = {
  0x000214E8, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 }
};
static const GUID g_iid_contextmenu = {
  0x000214E4, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 }
};
static const GUID g_iid_classfactory = {
  0x00000001, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 }
};

static const char CLSID_TEXT[] = "{B7C1F0A2-9D31-4B6E-9E52-7A5C3F1D2B10}";
static const char HANDLER_KEY[] = "7zx";

#define CMD_EXTRACT_HERE  0
#define CMD_EXTRACT_TO    1
#define CMD_ADD           2

/* ------------------------------------------------------------ tiny string */
static int sl_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void sl_cpy(char *d, int cap, const char *s)
{
  int i = 0;
  while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
  d[i] = 0;
}

static void sl_cat(char *d, int cap, const char *s)
{
  int i = sl_len(d), j = 0;
  while (s[j] && i < cap - 1) { d[i++] = s[j++]; }
  d[i] = 0;
}

/* ZeroMemory would pull in memset from the CRT that is not linked here */
static void sl_zero(void *p, int n)
{
  unsigned char *b = (unsigned char *)p;
  int i;
  for (i = 0; i < n; i++) b[i] = 0;
}

static int sl_ieq_ext(const char *name, const char *ext)
{
  int n = sl_len(name), m = sl_len(ext), i;
  if (n < m) return 0;
  for (i = 0; i < m; i++) {
    char a = name[n - m + i], b = ext[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return 0;
  }
  return 1;
}

static int guid_eq(const GUID *a, const GUID *b)
{
  const unsigned char *x = (const unsigned char *)a;
  const unsigned char *y = (const unsigned char *)b;
  int i;
  for (i = 0; i < (int)sizeof(GUID); i++)
    if (x[i] != y[i]) return 0;
  return 1;
}

/* --------------------------------------------------------------- the object */
typedef struct {
  IShellExtInitVtbl *vtInit;      /* must stay first */
  IContextMenuVtbl  *vtMenu;
  LONG  ref;
  int   nFiles;
  char  files[ZX_MAXSEL][ZX_PATH];
  int   isDir[ZX_MAXSEL];
} Ctx;

static LONG g_objects;             /* for DllCanUnloadNow */
static HINSTANCE g_dll;
static char g_dllPath[ZX_PATH];
static char g_exePath[ZX_PATH];

#define AS_CTX(p) ((Ctx *)(void *)(p))
#define AS_INIT(p) ((Ctx *)(void *)((char *)(p) - offsetof(Ctx, vtInit)))
#define AS_MENU(p) ((Ctx *)(void *)((char *)(p) - offsetof(Ctx, vtMenu)))

static void path_of_module(HMODULE mod, char *out)
{
  if (!GetModuleFileNameA(mod, out, ZX_PATH)) out[0] = 0;
}

/* the 7zx.exe that sits next to this DLL */
static const char *exe_path(void)
{
  int i, cut = -1;
  if (g_exePath[0]) return g_exePath;
  if (!g_dllPath[0]) path_of_module(g_dll, g_dllPath);
  sl_cpy(g_exePath, ZX_PATH, g_dllPath);
  for (i = 0; g_exePath[i]; i++)
    if (g_exePath[i] == '\\' || g_exePath[i] == '/') { cut = i; break; }
  /* cut at the LAST separator */
  for (i = 0; g_exePath[i]; i++)
    if (g_exePath[i] == '\\' || g_exePath[i] == '/') cut = i;
  if (cut >= 0) g_exePath[cut + 1] = 0; else g_exePath[0] = 0;
  sl_cat(g_exePath, ZX_PATH, "7zx.exe");
  return g_exePath;
}

/* --------------------------------------------------------------- IUnknown */
static HRESULT STDMETHODCALLTYPE ctx_qi(void *self, const GUID *riid, void **ppv)
{
  Ctx *c = AS_INIT(self);
  if (!ppv) return E_POINTER;
  *ppv = 0;
  if (guid_eq(riid, &g_iid_unknown) || guid_eq(riid, &g_iid_shellextinit))
    *ppv = &c->vtInit;
  else if (guid_eq(riid, &g_iid_contextmenu))
    *ppv = &c->vtMenu;
  if (!*ppv) return E_NOINTERFACE;
  c->ref++;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE menu_qi(void *self, const GUID *riid, void **ppv)
{
  return ctx_qi(&AS_MENU(self)->vtInit, riid, ppv);
}

static ULONG STDMETHODCALLTYPE ctx_addref(void *self)
{
  return (ULONG)++AS_INIT(self)->ref;
}

static ULONG STDMETHODCALLTYPE menu_addref(void *self)
{
  return (ULONG)++AS_MENU(self)->ref;
}

static ULONG STDMETHODCALLTYPE ctx_release(void *self)
{
  Ctx *c = AS_INIT(self);
  if (--c->ref == 0) {
    g_objects--;
    LocalFree((HLOCAL)c);
    return 0;
  }
  return (ULONG)c->ref;
}

static ULONG STDMETHODCALLTYPE menu_release(void *self)
{
  return ctx_release(&AS_MENU(self)->vtInit);
}

/* ------------------------------------------------------------ IShellExtInit */
static HRESULT STDMETHODCALLTYPE ctx_initialize(void *self,
                                                LPCITEMIDLIST pidlFolder,
                                                LPDATAOBJECT dataObj,
                                                HKEY progId)
{
  Ctx *c = AS_INIT(self);
  FORMATETC fe;
  STGMEDIUM sm;
  void **vtbl;
  HRESULT (STDMETHODCALLTYPE *getData)(void *, FORMATETC *, STGMEDIUM *);

  (void)pidlFolder;
  (void)progId;

  c->nFiles = 0;
  if (!dataObj) return S_OK;

  fe.cfFormat = CF_HDROP;
  fe.ptd = NULL;
  fe.dwAspect = DVASPECT_CONTENT;
  fe.lindex = -1;
  fe.tymed = TYMED_HGLOBAL;

  /* IDataObject::GetData is slot 3 of its vtable; calling it through a
   * function pointer keeps this file free of any C++ or oleauto dependency */
  vtbl = *(void ***)dataObj;
  getData = (HRESULT (STDMETHODCALLTYPE *)(void *, FORMATETC *, STGMEDIUM *))vtbl[3];

  sl_zero(&sm, sizeof(sm));
  if (FAILED(getData(dataObj, &fe, &sm))) return S_OK;

  if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
    HDROP drop = (HDROP)sm.hGlobal;
    UINT total = DragQueryFileA(drop, 0xFFFFFFFF, NULL, 0);
    UINT i;
    for (i = 0; i < total && c->nFiles < ZX_MAXSEL; i++) {
      char path[ZX_PATH];
      DWORD attr;
      if (!DragQueryFileA(drop, i, path, ZX_PATH)) continue;
      sl_cpy(c->files[c->nFiles], ZX_PATH, path);
      attr = GetFileAttributesA(path);
      c->isDir[c->nFiles] = (attr != 0xFFFFFFFFL) &&
                            ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
      c->nFiles++;
    }
    GlobalFree(sm.hGlobal);     /* released by hand: no ole32 in the import table */
  }
  return S_OK;
}

/* ------------------------------------------------------------ IContextMenu */
static HRESULT STDMETHODCALLTYPE ctx_query_menu(void *self, HMENU hMenu,
                                                UINT indexMenu, UINT idCmdFirst,
                                                UINT idCmdLast, UINT flags)
{
  Ctx *c = AS_MENU(self);
  UINT id = idCmdFirst;
  char text[ZX_PATH + 32];
  int i, all7z = 1, anyDir = 0;
  int nAdded = 0;

  if (!c->nFiles) return 0;
  if (flags & CMF_DEFAULTONLY) return 0;

  for (i = 0; i < c->nFiles; i++) {
    if (c->isDir[i]) { anyDir = 1; all7z = 0; }
    else if (!sl_ieq_ext(c->files[i], ".7z")) all7z = 0;
  }

  if (all7z && !anyDir) {
    if (id > idCmdLast) return 0;
    InsertMenuA(hMenu, indexMenu, MF_STRING | MF_BYPOSITION, id,
                "Extract with 7zx here");
    id++; nAdded++;
    if (c->nFiles == 1 && id <= idCmdLast) {
      /* "Extract to <archive name>\" */
      const char *p = c->files[0];
      int n = sl_len(p), cut = -1, k;
      char stem[ZX_PATH];
      for (k = 0; k < n; k++)
        if (p[k] == '\\' || p[k] == '/') cut = k;
      sl_cpy(stem, ZX_PATH, p + cut + 1);
      for (k = 0; stem[k]; k++)
        if (stem[k] == '.') { stem[k] = 0; break; }
      sl_cpy(text, sizeof(text), "Extract to \"");
      sl_cat(text, sizeof(text), stem);
      sl_cat(text, sizeof(text), "\\\"");
      InsertMenuA(hMenu, indexMenu + 1, MF_STRING | MF_BYPOSITION, id, text);
      id++; nAdded++;
    }
  } else {
    const char *p = c->files[0];
    int n = sl_len(p), cut = -1, k;
    char stem[ZX_PATH];
    for (k = 0; k < n; k++)
      if (p[k] == '\\' || p[k] == '/') cut = k;
    sl_cpy(stem, ZX_PATH, p + cut + 1);
    if (anyDir) {
      for (k = 0; stem[k]; k++) ; /* keep the folder name as is */
    } else {
      for (k = 0; stem[k]; k++)
        if (stem[k] == '.') { stem[k] = 0; break; }
    }
    if (id <= idCmdLast) {
      sl_cpy(text, sizeof(text), "Add to \"");
      sl_cat(text, sizeof(text), stem);
      if (anyDir) sl_cat(text, sizeof(text), ".7z");
      else sl_cat(text, sizeof(text), ".7z");
      sl_cat(text, sizeof(text), "\"");
      InsertMenuA(hMenu, indexMenu, MF_STRING | MF_BYPOSITION, id, text);
      id++; nAdded++;
    }
  }

  return MAKE_HRESULT(SEVERITY_SUCCESS, 0, (WORD)nAdded);
}

static void dir_of(const char *path, char *out)
{
  int i, cut = -1;
  sl_cpy(out, ZX_PATH, path);
  for (i = 0; out[i]; i++)
    if (out[i] == '\\' || out[i] == '/') cut = i;
  if (cut >= 0) out[cut] = 0;
  else out[0] = 0;                     /* no folder part: stay relative */
}

/* folder + separator + name, without a stray leading "\." */
static void sl_join(const char *dir, const char *name, char *out, int cap)
{
  sl_cpy(out, cap, dir);
  if (dir[0]) sl_cat(out, cap, "\\");
  sl_cat(out, cap, name);
}

static HRESULT STDMETHODCALLTYPE ctx_invoke(void *self, LPCMINVOKECOMMANDINFO ici)
{
  Ctx *c = AS_MENU(self);
  char cmd[4096], dir[ZX_PATH], stem[ZX_PATH], target[ZX_PATH];
  STARTUPINFOA si;
  PROCESS_INFORMATION pi;
  int id, i;

  if (!c->nFiles) return E_FAIL;
  if (HIWORD(ici->lpVerb) != 0) return E_INVALIDARG;   /* string verbs: not ours */
  id = LOWORD(ici->lpVerb);

  sl_zero(cmd, sizeof(cmd));
  sl_cpy(cmd, sizeof(cmd), "\"");
  sl_cat(cmd, sizeof(cmd), exe_path());
  sl_cat(cmd, sizeof(cmd), "\" ");

  if (id == CMD_EXTRACT_HERE) {
    sl_cat(cmd, sizeof(cmd), "x \"");
    sl_cat(cmd, sizeof(cmd), c->files[0]);
    dir_of(c->files[0], dir);
    sl_cat(cmd, sizeof(cmd), "\" -o\"");
    sl_cat(cmd, sizeof(cmd), dir[0] ? dir : ".");
    sl_cat(cmd, sizeof(cmd), "\" -y");
  } else if (id == CMD_EXTRACT_TO) {
    int n = sl_len(c->files[0]), cut = -1, k;
    for (k = 0; k < n; k++)
      if (c->files[0][k] == '\\' || c->files[0][k] == '/') cut = k;
    sl_cpy(stem, ZX_PATH, c->files[0] + cut + 1);
    for (k = 0; stem[k]; k++)
      if (stem[k] == '.') { stem[k] = 0; break; }
    dir_of(c->files[0], dir);
    sl_cat(cmd, sizeof(cmd), "x \"");
    sl_cat(cmd, sizeof(cmd), c->files[0]);
    sl_cat(cmd, sizeof(cmd), "\" -o\"");
    sl_cat(cmd, sizeof(cmd), dir[0] ? dir : ".");
    sl_cat(cmd, sizeof(cmd), "\\");
    sl_cat(cmd, sizeof(cmd), stem);
    sl_cat(cmd, sizeof(cmd), "\" -y");
  } else if (id == CMD_ADD) {
    int n = sl_len(c->files[0]), cut = -1, k;
    for (k = 0; k < n; k++)
      if (c->files[0][k] == '\\' || c->files[0][k] == '/') cut = k;
    sl_cpy(stem, ZX_PATH, c->files[0] + cut + 1);
    if (!c->isDir[0])
      for (k = 0; stem[k]; k++)
        if (stem[k] == '.') { stem[k] = 0; break; }
    dir_of(c->files[0], dir);
    sl_cat(stem, ZX_PATH, ".7z");
    sl_join(dir, stem, target, ZX_PATH);
    sl_cat(cmd, sizeof(cmd), "a -y \"");
    sl_cat(cmd, sizeof(cmd), target);
    sl_cat(cmd, sizeof(cmd), "\"");
    for (i = 0; i < c->nFiles; i++) {
      sl_cat(cmd, sizeof(cmd), " \"");
      sl_cat(cmd, sizeof(cmd), c->files[i]);
      sl_cat(cmd, sizeof(cmd), "\"");
    }
  } else {
    return E_INVALIDARG;
  }

  sl_zero(&si, sizeof(si));
  si.cb = sizeof(si);
  sl_zero(&pi, sizeof(pi));
  dir_of(c->files[0], dir);
  si.lpTitle = (LPSTR)"7zx";     /* ignored on 9x, used on NT for the console */
  if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL,
                      dir[0] ? dir : NULL, &si, &pi))
    return E_FAIL;
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ctx_get_cmd_string(void *self, UINT_PTR id,
                                                    UINT type, UINT *reserved,
                                                    LPSTR name, UINT cchMax)
{
  const char *help = "";
  (void)self; (void)reserved;
  if (type == GCS_VERBA) help = "7zx";
  else if (type == GCS_HELPTEXTA) {
    if (id == CMD_EXTRACT_HERE) help = "Extract this archive into the current folder";
    else if (id == CMD_EXTRACT_TO) help = "Extract into a folder named after the archive";
    else help = "Compress the selection into a .7z archive";
  } else if (type == GCS_VALIDATEA) return S_OK;
  sl_cpy(name, (int)cchMax, help);
  return S_OK;
}

/* --------------------------------------------------------------- vtables */
/* the casts below only paper over the C type names: the vtable layout is
 * exactly what COM expects (stdcall, three IUnknown slots first) */
static IShellExtInitVtbl g_vtInit = {
  (HRESULT (STDMETHODCALLTYPE *)(IShellExtInit *, const GUID *, void **))ctx_qi,
  (ULONG (STDMETHODCALLTYPE *)(IShellExtInit *))ctx_addref,
  (ULONG (STDMETHODCALLTYPE *)(IShellExtInit *))ctx_release,
  (HRESULT (STDMETHODCALLTYPE *)(IShellExtInit *, LPCITEMIDLIST, LPDATAOBJECT,
                                 HKEY))ctx_initialize
};

static IContextMenuVtbl g_vtMenu = {
  (HRESULT (STDMETHODCALLTYPE *)(IContextMenu *, const GUID *, void **))menu_qi,
  (ULONG (STDMETHODCALLTYPE *)(IContextMenu *))menu_addref,
  (ULONG (STDMETHODCALLTYPE *)(IContextMenu *))menu_release,
  (HRESULT (STDMETHODCALLTYPE *)(IContextMenu *, HMENU, UINT, UINT, UINT,
                                 UINT))ctx_query_menu,
  (HRESULT (STDMETHODCALLTYPE *)(IContextMenu *,
                                 LPCMINVOKECOMMANDINFO))ctx_invoke,
  (HRESULT (STDMETHODCALLTYPE *)(IContextMenu *, UINT_PTR, UINT, UINT *,
                                 LPSTR, UINT))ctx_get_cmd_string
};

/* ---------------------------------------------------------- class factory */
typedef struct {
  IClassFactoryVtbl *vt;
  LONG ref;
} Factory;

static HRESULT STDMETHODCALLTYPE fac_qi(void *self, const GUID *riid, void **ppv)
{
  Factory *f = (Factory *)self;
  if (!ppv) return E_POINTER;
  *ppv = 0;
  if (guid_eq(riid, &g_iid_unknown) || guid_eq(riid, &g_iid_classfactory)) {
    *ppv = &f->vt;
    f->ref++;
    return S_OK;
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE fac_addref(void *self)
{
  return (ULONG)++((Factory *)self)->ref;
}

static ULONG STDMETHODCALLTYPE fac_release(void *self)
{
  Factory *f = (Factory *)self;
  if (--f->ref == 0) { LocalFree((HLOCAL)f); return 0; }
  return (ULONG)f->ref;
}

static HRESULT STDMETHODCALLTYPE fac_create(void *self, void *outer,
                                            const GUID *riid, void **ppv)
{
  Ctx *c;
  (void)self;
  if (outer) return CLASS_E_NOAGGREGATION;
  if (!ppv) return E_POINTER;
  *ppv = 0;
  c = (Ctx *)LocalAlloc(LPTR, sizeof(Ctx));
  if (!c) return E_OUTOFMEMORY;
  c->vtInit = &g_vtInit;
  c->vtMenu = &g_vtMenu;
  c->ref = 1;
  c->nFiles = 0;
  g_objects++;
  return ctx_qi(&c->vtInit, riid, ppv);
}

static HRESULT STDMETHODCALLTYPE fac_lock(void *self, BOOL lock)
{
  (void)self; (void)lock;
  return S_OK;
}

static IClassFactoryVtbl g_vtFactory = {
  (HRESULT (STDMETHODCALLTYPE *)(IClassFactory *, const GUID *, void **))fac_qi,
  (ULONG (STDMETHODCALLTYPE *)(IClassFactory *))fac_addref,
  (ULONG (STDMETHODCALLTYPE *)(IClassFactory *))fac_release,
  (HRESULT (STDMETHODCALLTYPE *)(IClassFactory *, IUnknown *, const GUID *,
                                 void **))fac_create,
  (HRESULT (STDMETHODCALLTYPE *)(IClassFactory *, BOOL))fac_lock
};

/* ------------------------------------------------------------------ exports */
HRESULT __stdcall DllGetClassObject(const GUID *clsid, const GUID *riid,
                                    void **ppv)
{
  Factory *f;
  if (!guid_eq(clsid, &g_clsid)) return CLASS_E_CLASSNOTAVAILABLE;
  if (!ppv) return E_POINTER;
  f = (Factory *)LocalAlloc(LPTR, sizeof(Factory));
  if (!f) return E_OUTOFMEMORY;
  f->vt = &g_vtFactory;
  f->ref = 1;
  return fac_qi(f, riid, ppv);
}

HRESULT __stdcall DllCanUnloadNow(void)
{
  return g_objects ? S_FALSE : S_OK;
}

/* ------------------------------------------------------------- registration */
static int reg_set(HKEY root, const char *key, const char *value,
                   const char *data)
{
  HKEY h;
  LONG rc;
  if (RegCreateKeyExA(root, key, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) != 0)
    return 0;
  rc = RegSetValueExA(h, value, 0, REG_SZ, (const BYTE *)data,
                      (DWORD)(sl_len(data) + 1));
  RegCloseKey(h);
  return rc == 0;
}

static void reg_del(HKEY root, const char *key, const char *value)
{
  HKEY h;
  if (RegOpenKeyExA(root, key, 0, KEY_WRITE, &h) != 0) return;
  if (value) RegDeleteValueA(h, value);
  RegCloseKey(h);
  if (!value) RegDeleteKeyA(root, key);
}

HRESULT __stdcall DllRegisterServer(void)
{
  char key[ZX_PATH + 64];
  char dll[ZX_PATH];
  int ok = 1;

  path_of_module(g_dll, dll);

  sl_cpy(key, sizeof(key), "CLSID\\");
  sl_cat(key, sizeof(key), CLSID_TEXT);
  ok &= reg_set(HKEY_CLASSES_ROOT, key, NULL, "7zx shell extension");
  sl_cat(key, sizeof(key), "\\InprocServer32");
  ok &= reg_set(HKEY_CLASSES_ROOT, key, NULL, dll);
  ok &= reg_set(HKEY_CLASSES_ROOT, key, "ThreadingModel", "Apartment");

  /* every file: the handler decides by extension whether it shows anything */
  sl_cpy(key, sizeof(key), "*\\shellex\\ContextMenuHandlers\\");
  sl_cat(key, sizeof(key), HANDLER_KEY);
  ok &= reg_set(HKEY_CLASSES_ROOT, key, NULL, CLSID_TEXT);

  /* folders */
  sl_cpy(key, sizeof(key), "Directory\\shellex\\ContextMenuHandlers\\");
  sl_cat(key, sizeof(key), HANDLER_KEY);
  ok &= reg_set(HKEY_CLASSES_ROOT, key, NULL, CLSID_TEXT);

  /* also for drives and the desktop root, like 7-Zip does */
  sl_cpy(key, sizeof(key), "Drive\\shellex\\ContextMenuHandlers\\");
  sl_cat(key, sizeof(key), HANDLER_KEY);
  reg_set(HKEY_CLASSES_ROOT, key, NULL, CLSID_TEXT);

  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
  return ok ? S_OK : E_FAIL;
}

HRESULT __stdcall DllUnregisterServer(void)
{
  char key[ZX_PATH + 64];

  sl_cpy(key, sizeof(key), "CLSID\\");
  sl_cat(key, sizeof(key), CLSID_TEXT);
  sl_cat(key, sizeof(key), "\\InprocServer32");
  reg_del(HKEY_CLASSES_ROOT, key, NULL);           /* empty now */
  sl_cpy(key, sizeof(key), "CLSID\\");
  sl_cat(key, sizeof(key), CLSID_TEXT);
  reg_del(HKEY_CLASSES_ROOT, key, NULL);

  sl_cpy(key, sizeof(key), "*\\shellex\\ContextMenuHandlers\\");
  sl_cat(key, sizeof(key), HANDLER_KEY);
  reg_del(HKEY_CLASSES_ROOT, key, NULL);

  sl_cpy(key, sizeof(key), "Directory\\shellex\\ContextMenuHandlers\\");
  sl_cat(key, sizeof(key), HANDLER_KEY);
  reg_del(HKEY_CLASSES_ROOT, key, NULL);

  sl_cpy(key, sizeof(key), "Drive\\shellex\\ContextMenuHandlers\\");
  sl_cat(key, sizeof(key), HANDLER_KEY);
  reg_del(HKEY_CLASSES_ROOT, key, NULL);

  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
  return S_OK;
}

/* -------------------------------------------------------------------- entry */
BOOL __stdcall DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    g_dll = inst;
    path_of_module(inst, g_dllPath);
    /* no DisableThreadLibraryCalls: it is not guaranteed on Windows 95 shells
     * and this DLL ignores thread notifications anyway */
  }
  return TRUE;
}
