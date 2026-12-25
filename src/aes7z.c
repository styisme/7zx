/* aes7z.c -- 7zAES (AES-256-CBC + SHA-256 key schedule) decoder
 *
 * 7-Zip stores encrypted folders with a "7zAES" coder in front of the
 * compressor. The coder properties are:
 *
 *   byte 0 : bits 0..5  number of SHA-256 cycles (0..24, or 0x3F = plain copy)
 *            bit  6     IV present (plus low nibble count in byte 1)
 *            bit  7     salt present (plus high nibble count in byte 1)
 *   byte 1 : high nibble = extra salt bytes, low nibble = extra IV bytes
 *   then   : salt bytes, IV bytes
 *
 * Key = SHA-256( salt || password-UTF16LE || counter-LE64 ) iterated
 * 2^cycles times; the cipher is AES-256-CBC without padding: only whole
 * 16-byte blocks are encrypted, the trailing 0..15 bytes are stored as is.
 *
 * Everything here is plain C on top of the SDK's Aes.c / Sha256.c, so the
 * Windows 95 build gets encryption support without any CRT or C++.
 */
#include "z7x.h"

#include "Aes.h"
#include "Sha256.h"

#define ZX7Z_MAX_PASS 256
#define ZX7Z_MAX_SALT 16
#define ZX7Z_MAX_IV   16
#define ZX7Z_AES_CYCLES 19

static U8 g_pass[ZX7Z_MAX_PASS];
static unsigned g_passLen;
static int g_havePass;
static int g_aesReady;
static int g_aesUsed;

void zx7z_set_password(const char *ansi)
{
  U8 tmp[ZX7Z_MAX_PASS * 2];
  unsigned n;

  g_passLen = 0;
  g_havePass = 0;
  if (!ansi || !*ansi) return;
  n = zx_ansi_to_utf16(ansi, tmp, sizeof(tmp));
  if (n >= 2) n -= 2;                       /* drop the UTF-16 terminator */
  if (n > sizeof(g_pass)) n = sizeof(g_pass);
  if (!n) return;
  zx_memcpy(g_pass, tmp, n);
  g_passLen = n;
  g_havePass = 1;
}

int zx7z_have_password(void) { return g_havePass; }
int zx7z_aes_used(void) { return g_aesUsed; }

static void put_le64(U8 *p, U64 v)
{
  unsigned i;
  for (i = 0; i < 8; i++) { p[i] = (U8)(v & 0xFF); v >>= 8; }
}

static void derive_key(const U8 *salt, unsigned saltSize, unsigned cycles, U8 *key)
{
  unsigned i;
  if (cycles == 0x3F) {
    /* "no key derivation": salt and password are used directly */
    unsigned pos = 0;
    for (i = 0; i < saltSize && pos < 32; i++) key[pos++] = salt[i];
    for (i = 0; i < g_passLen && pos < 32; i++) key[pos++] = g_pass[i];
    for (; pos < 32; pos++) key[pos] = 0;
    return;
  }
  {
    CSha256 sha;
    U8 buf[8 + ZX7Z_MAX_SALT + ZX7Z_MAX_PASS];
    size_t bufSize;
    U64 rounds = (cycles >= 32) ? 0 : ((U64)1 << cycles);

    zx_memcpy(buf, salt, saltSize);
    zx_memcpy(buf + saltSize, g_pass, g_passLen);
    bufSize = 8 + saltSize + g_passLen;
    zx_memset(buf + bufSize - 8, 0, 8);

    Sha256_Init(&sha);
    for (i = 0; i < (unsigned)rounds; i++) {
      put_le64(buf + bufSize - 8, (U64)i);
      Sha256_Update(&sha, buf, bufSize);
    }
    Sha256_Final(&sha, key);
  }
}

/* Decrypt `size` bytes in place. Returns 1 on success, 0 when the password is
 * missing or the properties are malformed. */
int zx7z_aes_decode(const U8 *props, unsigned propsSize, U8 *data, size_t size)
{
  U8 salt[ZX7Z_MAX_SALT], iv[ZX7Z_MAX_IV], key[32];
  unsigned cycles, saltSize = 0, ivSize = 0, i;
  Byte b0, b1;
  UInt32 ivAesBuf[AES_NUM_IVMRK_WORDS + 4];
  UInt32 *ivAes;

  if (!props || propsSize == 0) return 0;
  if (!g_havePass) return 0;

  b0 = props[0];
  cycles = (unsigned)(b0 & 0x3F);
  zx_memset(salt, 0, sizeof(salt));
  zx_memset(iv, 0, sizeof(iv));

  if ((b0 & 0xC0) != 0) {
    if (propsSize < 2) return 0;
    b1 = props[1];
    saltSize = (unsigned)((b0 >> 7) & 1) + (unsigned)(b1 >> 4);
    ivSize = (unsigned)((b0 >> 6) & 1) + (unsigned)(b1 & 0x0F);
    if (saltSize > ZX7Z_MAX_SALT || ivSize > ZX7Z_MAX_IV) return 0;
    if (propsSize < 2 + saltSize + ivSize) return 0;
    for (i = 0; i < saltSize; i++) salt[i] = props[2 + i];
    for (i = 0; i < ivSize; i++) iv[i] = props[2 + saltSize + i];
  }

  derive_key(salt, saltSize, cycles, key);

  if (!g_aesReady) { AesGenTables(); g_aesReady = 1; }

  ivAes = (UInt32 *)(void *)(((size_t)ivAesBuf + 15u) & ~(size_t)15u);
  AesCbc_Init(ivAes, iv);
  Aes_SetKey_Dec(ivAes + 4, key, 32);
  g_aesUsed = 1;
  if (size >= AES_BLOCK_SIZE)
    AesCbc_Decode(ivAes, data, size / AES_BLOCK_SIZE);
  /* tail bytes (size % 16) stay untouched, exactly like 7-Zip writes them */
  return 1;
}

/* ---------------------------------------------------------------- encoding */
/* 7-Zip's defaults: 19 KDF cycles, 16 byte IV, no salt, so the properties are
 * { 0x13 | 0x40, 0x0F, iv[16] }. The IV is filled from the clock so two runs
 * never produce the same ciphertext. */
static U64 g_ivCounter;

int zx7z_aes_make_props(U8 *props, unsigned *propsSize)
{
  U8 seed[32];
  CSha256 sha;
  U64 mix;
  unsigned i;

  if (!g_havePass) return 0;
  g_ivCounter++;
  mix = zx_now_ft() ^ (g_ivCounter * 0x9E3779B97F4A7C15ull);
  for (i = 0; i < 8; i++) seed[i] = (U8)(mix >> (8 * i));
  Sha256_Init(&sha);
  Sha256_Update(&sha, seed, 8);
  Sha256_Update(&sha, g_pass, g_passLen);
  Sha256_Final(&sha, seed);

  props[0] = (U8)(ZX7Z_AES_CYCLES | 0x40);   /* IV present, no salt */
  props[1] = 0x0F;                        /* 1 + 15 = 16 IV bytes */
  for (i = 0; i < 16; i++) props[2 + i] = seed[i];
  *propsSize = 18;
  return 1;
}

typedef struct
{
  UInt32 ivAes[4 + AES_NUM_IVMRK_WORDS];
} ZxAesEnc;

void *zx7z_aes_enc_open(const U8 *props, unsigned propsSize)
{
  U8 salt[ZX7Z_MAX_SALT], iv[ZX7Z_MAX_IV], key[32];
  unsigned cycles, saltSize = 0, ivSize = 0, i;
  Byte b0, b1;
  ZxAesEnc *c;

  if (!props || propsSize == 0 || !g_havePass) return 0;
  b0 = props[0];
  cycles = (unsigned)(b0 & 0x3F);
  zx_memset(salt, 0, sizeof(salt));
  zx_memset(iv, 0, sizeof(iv));
  if ((b0 & 0xC0) != 0) {
    if (propsSize < 2) return 0;
    b1 = props[1];
    saltSize = (unsigned)((b0 >> 7) & 1) + (unsigned)(b1 >> 4);
    ivSize = (unsigned)((b0 >> 6) & 1) + (unsigned)(b1 & 0x0F);
    if (saltSize > ZX7Z_MAX_SALT || ivSize > ZX7Z_MAX_IV) return 0;
    if (propsSize < 2 + saltSize + ivSize) return 0;
    for (i = 0; i < saltSize; i++) salt[i] = props[2 + i];
    for (i = 0; i < ivSize; i++) iv[i] = props[2 + saltSize + i];
  }
  derive_key(salt, saltSize, cycles, key);
  if (!g_aesReady) { AesGenTables(); g_aesReady = 1; }

  c = (ZxAesEnc *)zx_alloc(sizeof(ZxAesEnc));
  if (!c) return 0;
  AesCbc_Init(c->ivAes, iv);
  Aes_SetKey_Enc(c->ivAes + 4, key, 32);
  g_aesUsed = 1;
  return c;
}

void zx7z_aes_enc_block(void *h, U8 *block)
{
  ZxAesEnc *c = (ZxAesEnc *)h;
  if (c) AesCbc_Encode(c->ivAes, block, 1);
}

void zx7z_aes_enc_close(void *h) { if (h) zx_free(h); }
