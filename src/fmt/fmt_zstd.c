/* fmt_zstd.c -- Zstandard (.zst) frames, read only
 *
 * The decoder itself is Igor Pavlov's C implementation that ships with
 * 7-Zip 26.06 (third_party/lzma-sdk/C/ZstdDec.c, BSD 3 clause).  This file
 * is only the glue: it feeds the compressed bytes from the archive file,
 * hands the decoder a scratch window and pushes the output to the sink.
 */
#include "../xfmt.h"
#include "7zTypes.h"
#include "ZstdDec.h"

static void *zs_alloc(ISzAllocPtr p, size_t size)
{
  (void)p;
  return zx_alloc((U32)size);
}

static void zs_free(ISzAllocPtr p, void *addr)
{
  (void)p;
  if (addr) zx_free(addr);
}

static const ISzAlloc g_zs_alloc = { zs_alloc, zs_free };

int xf_zstd_decode(XArc *a, XSink *sink, U64 *outp)
{
  ZxFile *f = xf_file(a);
  CZstdDec *dec;
  CZstdDecState st;
  U8 *in = NULL;
  size_t inSize = 1 << 17;
  int finished = 0;
  int rc = 0;
  U64 produced = 0;

  dec = ZstdDec_Create(&g_zs_alloc, &g_zs_alloc);
  in = (U8 *)zx_alloc((U32)inSize);
  if (!dec || !in) {
    if (dec) ZstdDec_Destroy(dec);
    if (in) zx_free(in);
    xf_set_error(a, "out of memory for the zstd decoder");
    return 2;
  }
  ZstdDecState_Clear(&st);
  ZstdDec_Init(dec);
  st.inBuf = in;
  st.inPos = 0;
  st.inLim = 0;

  for (;;) {
    SRes sres;
    size_t startPos, flush;
    int stop;

    if (st.inPos == st.inLim && !finished) {
      size_t got;
      st.inPos = 0;
      st.inLim = 0;
      got = zx_read(f, in, (U32)inSize);
      if (!got) finished = 1;
      st.inLim = got;
    }

    startPos = st.inPos;
    sres = ZstdDec_Decode(dec, &st);

    /* hand the freshly decoded bytes to the caller */
    flush = st.winPos - st.wrPos;
    if (flush) {
      if (sink && sink->write &&
          !sink->write(sink->h, st.win + st.wrPos, flush)) { rc = 3; break; }
      st.wrPos += flush;
      produced += flush;
    }

    stop = (sres != 0) || st.status == ZSTD_STATUS_OUT_REACHED ||
           (finished && st.inPos == st.inLim);
    if (stop) {
      CZstdDecResInfo ri;
      ZstdDec_GetResInfo(dec, &st, sres, &ri);
      if (sres != 0 && ri.decode_SRes == 0)
        ri.decode_SRes = sres;
      if (ri.decode_SRes == SZ_ERROR_CRC) {
        xf_set_error(a, "zstd checksum mismatch");
        rc = 2;
      } else if (ri.decode_SRes == SZ_ERROR_MEM) {
        xf_set_error(a, "out of memory in the zstd decoder");
        rc = 2;
      } else if (ri.decode_SRes == SZ_ERROR_UNSUPPORTED) {
        xf_set_error(a, "unsupported zstd feature");
        rc = 2;
      } else if (ri.decode_SRes != 0 || ri.is_NonFinishedFrame) {
        xf_set_error(a, ri.decode_SRes == SZ_ERROR_INPUT_EOF
                        ? "truncated zstd stream" : "corrupt zstd stream");
        rc = 2;
      }
      (void)startPos;
      break;
    }
  }

  ZstdDec_Destroy(dec);
  zx_free(in);
  if (outp) *outp = produced;
  return rc;
}
