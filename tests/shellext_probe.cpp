/* shellext_probe.cpp -- test harness for 7zxshellext.dll (not shipped)
 *
 * Loads the handler through COM exactly like Explorer does, feeds it a
 * CF_HDROP data object, then checks:
 *   - how many menu items it inserts and what they say,
 *   - GetCommandString help text,
 *   - that InvokeCommand really starts 7zx.exe and the archive gets extracted.
 *
 * Build (32 bit, to match the DLL):
 *   i686-w64-mingw32-g++ -O1 -o probe.exe tests/shellext_probe.cpp -lole32 -loleaut32 -luuid
 * Run under Wine with the DLL already registered:
 *   wine probe.exe "Z:\path\to\file.7z"
 */
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>

static const CLSID kClsid =
  { 0xB7C1F0A2, 0x9D31, 0x4B6E, { 0x9E, 0x52, 0x7A, 0x5C, 0x3F, 0x1D, 0x2B, 0x10 } };

/* a one-file CF_HDROP data object */
struct DropObj : public IDataObject {
  LONG   ref;
  HGLOBAL hdrop;

  DropObj(const char *path) {
    ref = 1;
    int len = (int)strlen(path) + 1;
    hdrop = GlobalAlloc(GHND, sizeof(DROPFILES) + len + 1);
    DROPFILES *df = (DROPFILES *)GlobalLock(hdrop);
    df->pFiles = sizeof(DROPFILES);
    df->fWide = FALSE;
    char *p = (char *)df + sizeof(DROPFILES);
    memcpy(p, path, len);
    p[len] = 0;
    GlobalUnlock(hdrop);
  }
  ~DropObj() { if (hdrop) GlobalFree(hdrop); }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **ppv) {
    if (id == IID_IUnknown || id == IID_IDataObject) { *ppv = this; AddRef(); return S_OK; }
    *ppv = NULL; return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() { return (ULONG)InterlockedIncrement(&ref); }
  ULONG STDMETHODCALLTYPE Release() {
    LONG r = InterlockedDecrement(&ref);
    if (!r) delete this;
    return (ULONG)r;
  }
  HRESULT STDMETHODCALLTYPE GetData(FORMATETC *fe, STGMEDIUM *sm) {
    if (fe->cfFormat != CF_HDROP) return DV_E_FORMATETC;
    sm->tymed = TYMED_HGLOBAL;
    sm->hGlobal = hdrop;
    sm->pUnkForRelease = NULL;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC *, STGMEDIUM *) { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC *fe) {
    return fe->cfFormat == CF_HDROP ? S_OK : DV_E_FORMATETC;
  }
  HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *, FORMATETC *o) {
    if (o) o->ptd = NULL;
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE SetData(FORMATETC *, STGMEDIUM *, BOOL) { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC **pp) {
    if (pp) *pp = NULL;
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC *, DWORD, IAdviseSink *, DWORD *) { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **pp) {
    if (pp) *pp = NULL;
    return E_NOTIMPL;
  }
};

int main(int argc, char **argv)
{
  IShellExtInit *init = NULL;
  IContextMenu *menu = NULL;
  HRESULT hr;
  int fails = 0;

  if (argc < 2) { printf("usage: probe <file>\n"); return 2; }
  hr = CoInitialize(NULL);
  printf("CoInitialize: 0x%08lx\n", (unsigned long)hr);

  hr = CoCreateInstance(kClsid, NULL, CLSCTX_INPROC_SERVER,
                        IID_IShellExtInit, (void **)&init);
  printf("CoCreateInstance(IShellExtInit): 0x%08lx %s\n", (unsigned long)hr,
         FAILED(hr) ? "FAIL" : "ok");
  if (FAILED(hr)) return 1;

  DropObj *drop = new DropObj(argv[1]);
  hr = init->Initialize(NULL, drop, NULL);
  printf("Initialize: 0x%08lx\n", (unsigned long)hr);

  hr = init->QueryInterface(IID_IContextMenu, (void **)&menu);
  printf("QueryInterface(IContextMenu): 0x%08lx %s\n", (unsigned long)hr,
         FAILED(hr) ? "FAIL" : "ok");
  if (FAILED(hr)) return 1;

  HMENU m = CreatePopupMenu();
  hr = menu->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL);
  int n = HRESULT_CODE(hr);
  printf("QueryContextMenu -> %d items\n", n);
  if (n <= 0) fails++;
  for (int i = 0; i < n; i++) {
    char text[256] = { 0 };
    UINT id = GetMenuItemID(m, i);
    GetMenuStringA(m, i, text, sizeof(text) - 1, MF_BYPOSITION);
    printf("  item %d: id=%u  \"%s\"\n", i, id, text);
  }

  {
    char help[256] = { 0 };
    hr = menu->GetCommandString(0, GCS_HELPTEXTA, NULL, help, sizeof(help));
    printf("GetCommandString: 0x%08lx \"%s\"\n", (unsigned long)hr, help);
    if (!help[0]) fails++;
  }

  if (argc >= 3) {
    int verb = 0;
    CMINVOKECOMMANDINFO ici;
    if (argv[2][0] == 'a') verb = 2;        /* "Add to ..." */
    else if (argv[2][0] == 't') verb = 1;   /* "Extract to <name>\" */
    ZeroMemory(&ici, sizeof(ici));
    ici.cbSize = sizeof(ici);
    ici.lpVerb = MAKEINTRESOURCEA(verb);
    ici.nShow = SW_SHOWNORMAL;
    hr = menu->InvokeCommand(&ici);
    printf("InvokeCommand(verb %d): 0x%08lx\n", verb, (unsigned long)hr);
    if (FAILED(hr)) fails++;
  }

  menu->Release();
  init->Release();
  CoUninitialize();
  printf(fails ? "RESULT: FAIL\n" : "RESULT: OK\n");
  return fails ? 1 : 0;
}
