/* dragout.c -- drag the selected archive entries out to Explorer.
 *
 * A hand written IDataObject + IDropSource pair, exactly like the shell
 * extension in src/shell/shellext.c: plain C vtables, GUIDs defined locally so
 * the no-CRT build never needs libuuid, and CF_HDROP as the only format, which
 * is what Explorer, the desktop and every file manager understand.
 *
 * Windows 95 has OLE2 (DoDragDrop, CF_HDROP), so this works there as well.
 */
#include "../z7x.h"

#define _WIN32_IE 0x0400
#include <windows.h>
#include <shellapi.h>
#include <objidl.h>
#include <shlobj.h>

/* {0000010E-0000-0000-C000-000000000046} */
static const GUID g_iid_unknown = { 0x0000010E, 0x0000, 0x0000,
  { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
/* {00000121-0000-0000-C000-000000000046} */
static const GUID g_iid_dataobject = { 0x00000121, 0x0000, 0x0000,
  { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
/* {00000127-0000-0000-C000-000000000046} */
static const GUID g_iid_dropsource = { 0x00000127, 0x0000, 0x0000,
  { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

static int guid_eq(const GUID *a, const GUID *b)
{
  const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
  int i;
  for (i = 0; i < (int)sizeof(GUID); i++)
    if (p[i] != q[i]) return 0;
  return 1;
}

typedef struct {
  IDataObject vt;        /* must stay first */
  IDropSource vt2;
  LONG ref;
  HGLOBAL hg;            /* DROPFILES block handed out by GetData */
} DragObj;

static HRESULT STDMETHODCALLTYPE dr_qi(void *self, const GUID *riid, void **ppv);
static ULONG STDMETHODCALLTYPE dr_addref(void *self);
static ULONG STDMETHODCALLTYPE dr_release(void *self);
static HRESULT STDMETHODCALLTYPE dr_getdata(void *self, FORMATETC *fmt, STGMEDIUM *med);
static HRESULT STDMETHODCALLTYPE dr_getdatahere(void *self, FORMATETC *f, STGMEDIUM *m) { (void)self; (void)f; (void)m; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE dr_querygetdata(void *self, FORMATETC *fmt);
static HRESULT STDMETHODCALLTYPE dr_canon(void *self, FORMATETC *f, FORMATETC *o) { (void)self; (void)f; if (o) o->ptd = NULL; return DATA_S_SAMEFORMATETC; }
static HRESULT STDMETHODCALLTYPE dr_setdata(void *self, FORMATETC *f, STGMEDIUM *m, BOOL rel) { (void)self; (void)f; (void)m; (void)rel; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE dr_enumfmt(void *self, DWORD dir, IEnumFORMATETC **pp) { (void)self; (void)dir; if (pp) *pp = NULL; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE dr_advise(void *self, FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c) { (void)self; (void)f; (void)a; (void)s; (void)c; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE dr_unadvise(void *self, DWORD c) { (void)self; (void)c; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE dr_enumadv(void *self, IEnumSTATDATA **pp) { (void)self; if (pp) *pp = NULL; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE dr_querycontinue(void *self, BOOL esc, DWORD key, DWORD *effect);
static HRESULT STDMETHODCALLTYPE dr_givefeedback(void *self, DWORD effect) { (void)self; (void)effect; return DRAGDROP_S_USEDEFAULTCURSORS; }

static IDataObjectVtbl g_data_vtbl = {
  dr_qi, dr_addref, dr_release,
  dr_getdata, dr_getdatahere, dr_querygetdata, dr_canon,
  dr_setdata, dr_enumfmt, dr_advise, dr_unadvise, dr_enumadv
};

static IDropSourceVtbl g_drop_vtbl = {
  dr_qi, dr_addref, dr_release,
  dr_querycontinue, dr_givefeedback
};

static HRESULT STDMETHODCALLTYPE dr_qi(void *self, const GUID *riid, void **ppv)
{
  DragObj *d = (DragObj *)self;
  if (!ppv) return E_POINTER;
  *ppv = NULL;
  if (guid_eq(riid, &g_iid_unknown) || guid_eq(riid, &g_iid_dataobject)) {
    *ppv = &d->vt;
  } else if (guid_eq(riid, &g_iid_dropsource)) {
    *ppv = &d->vt2;
  } else {
    return E_NOINTERFACE;
  }
  dr_addref(self);
  return S_OK;
}

static ULONG STDMETHODCALLTYPE dr_addref(void *self)
{
  DragObj *d = (DragObj *)self;
  return (ULONG)(++d->ref);
}

static ULONG STDMETHODCALLTYPE dr_release(void *self)
{
  DragObj *d = (DragObj *)self;
  LONG r = --d->ref;
  if (r <= 0) {
    if (d->hg) GlobalFree(d->hg);
    zx_free(d);
    return 0;
  }
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE dr_getdata(void *self, FORMATETC *fmt, STGMEDIUM *med)
{
  DragObj *d = (DragObj *)self;
  if (!fmt || !med) return E_POINTER;
  if (fmt->cfFormat != CF_HDROP) return DV_E_FORMATETC;
  med->tymed = TYMED_HGLOBAL;
  med->hGlobal = d->hg;
  med->pUnkForRelease = NULL;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE dr_querygetdata(void *self, FORMATETC *fmt)
{
  (void)self;
  if (!fmt) return E_POINTER;
  return (fmt->cfFormat == CF_HDROP) ? S_OK : DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE dr_querycontinue(void *self, BOOL esc, DWORD key, DWORD *effect)
{
  (void)self; (void)key; (void)effect;
  if (esc) return DRAGDROP_S_CANCEL;
  if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return DRAGDROP_S_DROP;
  return S_OK;
}

/* files: absolute paths, already extracted to a temp folder */
int zx_ui_drag_files(void *owner, const char **files, unsigned n)
{
  DragObj *d;
  DROPFILES *df;
  HGLOBAL hg;
  SIZE_T size = sizeof(DROPFILES) + 1;
  unsigned i;
  char *p;
  HRESULT hr;

  if (!n || !files) return 0;
  for (i = 0; i < n; i++) size += zx_strlen(files[i]) + 1;

  hg = GlobalAlloc(GHND, size + 1);
  if (!hg) return 0;
  df = (DROPFILES *)GlobalLock(hg);
  if (!df) { GlobalFree(hg); return 0; }
  df->pFiles = sizeof(DROPFILES);
  df->fWide = 0;
  df->fNC = 0;
  df->pt.x = 0;
  df->pt.y = 0;
  p = (char *)df + sizeof(DROPFILES);
  for (i = 0; i < n; i++) {
    const char *s = files[i];
    while (*s) *p++ = *s++;
    *p++ = 0;
  }
  *p++ = 0;
  GlobalUnlock(hg);

  d = (DragObj *)zx_zalloc(sizeof(DragObj));
  if (!d) { GlobalFree(hg); return 0; }
  d->vt.lpVtbl = &g_data_vtbl;
  d->vt2.lpVtbl = &g_drop_vtbl;
  d->ref = 1;
  d->hg = hg;

  hr = DoDragDrop(&d->vt, &d->vt2, DROPEFFECT_COPY | DROPEFFECT_MOVE, (DWORD *)&i);
  dr_release(d);
  (void)owner;
  (void)hr;
  return 1;
}
