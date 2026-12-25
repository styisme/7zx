#!/bin/sh
# 7zx test suite.
#
#   ./tests/run_tests.sh                 # test dist/7zx (host build)
#   Z7X=/path/to/7zx.exe ./tests/run_tests.sh
#   REF7Z=/path/to/official/7zz ./tests/run_tests.sh   # adds cross-checks
#
# Every test works in a scratch directory and is independent of $PWD.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
Z7X=${Z7X:-$ROOT/dist/7zx}
REF7Z=${REF7Z:-}

# The RISC-V branch filter only exists in 7-Zip 23.00+ builds shipped with
# SDK 26.06; older reference binaries reject such archives, so detect it.
REF_HAS_RISCV=0
if [ -n "$REF7Z" ] && [ -x "$REF7Z" ]; then
  ref_info=$("$REF7Z" 2>&1)
  ref_ver=$(printf '%s\n' "$ref_info" | grep -oE '[0-9]+\.[0-9]+' | head -1)
  case "$ref_ver" in
    26.*|2[7-9].*|[3-9][0-9].*) REF_HAS_RISCV=1 ;;
  esac
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/7zx-test.XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT
PASS=0
FAIL=0

ok()   { PASS=$((PASS + 1)); printf '  PASS  %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL  %s\n' "$1"; }
banner() { printf '\n== %s ==\n' "$1"; }

# ---------------------------------------------------------------- fixtures
make_tree() {
  d=$1
  rm -rf "$d"
  mkdir -p "$d/sub" "$d/empty_dir"
  printf 'hello world\n'                > "$d/a.txt"
  printf '%s\n' "$d"                    > "$d/sub/dup.txt"
  printf 'hello world\n'                >> "$d/sub/dup.txt"
  : > "$d/empty.txt"
  # 200000 pseudo random bytes, deterministic (xor of a counter)
  awk 'BEGIN{for(i=0;i<200000;i++)printf "%c", (i*7+i/251)%256}' > "$d/sub/rand.bin"
  awk 'BEGIN{for(i=0;i<5000;i++)printf "line %05d of compressible text\n", i}' > "$d/big.txt"
  # non-ASCII name, to prove UTF-8 <-> UTF-16 name handling
  printf 'unicode name\n' > "$d/sub/中文名.txt"
}

# total_size DIR: sum of regular file sizes
total_size() { find "$1" -type f -exec cat {} + 2>/dev/null | wc -c | tr -d ' '; }

# compare_trees SRC DST: byte compare, ignoring directory mtimes
compare_trees() { diff -r "$1" "$2" >/dev/null 2>&1; }

# ---------------------------------------------------------------- tests
if [ ! -x "$Z7X" ]; then
  printf 'error: %s not found or not executable (run "make host" first)\n' "$Z7X" >&2
  exit 2
fi

banner "version"
"$Z7X" -version | sed 's/^/  /'
"$Z7X" -version | grep -q '^7zx ' && ok "prints banner" || bad "prints banner"
"$Z7X" -version | grep -qi 'engine' && ok "reports engine version" || bad "reports engine version"

make_tree "$TMP/data"
DATA_SIZE=$(total_size "$TMP/data")

banner "create + list + extract (solid, default -mx=5)"
( cd "$TMP" && "$Z7X" a s.7z data >/dev/null ) && ok "create" || bad "create"
[ -s "$TMP/s.7z" ] && ok "archive is non-empty" || bad "archive is non-empty"
"$Z7X" t "$TMP/s.7z" >/dev/null && ok "test (-t)" || bad "test (-t)"
"$Z7X" l "$TMP/s.7z" | grep -q 'sub' && ok "list shows paths" || bad "list shows paths"
mkdir "$TMP/x1"
( cd "$TMP/x1" && "$Z7X" x ../s.7z >/dev/null ) && ok "extract" || bad "extract"
compare_trees "$TMP/data" "$TMP/x1/data" && ok "extracted bytes identical to source" ||
  bad "extracted bytes identical to source"

banner "create with -ms=off (one folder per file)"
( cd "$TMP" && "$Z7X" a -ms=off ns.7z data >/dev/null ) && ok "create non-solid" || bad "create non-solid"
mkdir "$TMP/x2"
( cd "$TMP/x2" && "$Z7X" x ../ns.7z >/dev/null ) && ok "extract non-solid" || bad "extract non-solid"
compare_trees "$TMP/data" "$TMP/x2/data" && ok "non-solid roundtrip" || bad "non-solid roundtrip"

banner "compression levels"
for lvl in 0 1 5 9; do
  ( cd "$TMP" && "$Z7X" a "m$lvl.7z" -mx=$lvl data >/dev/null ) || { bad "-mx=$lvl create"; continue; }
  mkdir -p "$TMP/xm$lvl"
  ( cd "$TMP/xm$lvl" && "$Z7X" x "../m$lvl.7z" >/dev/null ) || { bad "-mx=$lvl extract"; continue; }
  compare_trees "$TMP/data" "$TMP/xm$lvl/data" && ok "-mx=$lvl roundtrip" || bad "-mx=$lvl roundtrip"
done
# dictionary size must grow with the level (file size is dominated by the
# incompressible fixture, so size is a poor proxy here)
dict_of() { "$Z7X" l "$1" | sed -n 's/^Method = LZMA2\?:\([0-9][0-9]*\)$/\1/p' | head -1; }
d0=$(dict_of "$TMP/m0.7z"); d9=$(dict_of "$TMP/m9.7z")
if [ -n "$d0" ] && [ -n "$d9" ] && [ "$d9" -gt "$d0" ]; then
  ok "dictionary grows with level (mx0 = 2^$d0, mx9 = 2^$d9)"
else
  bad "dictionary grows with level (mx0 = ${d0:-?}, mx9 = ${d9:-?})"
fi

banner "only empty files and directories (zero packed streams)"
mkdir -p "$TMP/empties/d1/d2"
: > "$TMP/empties/f1"; : > "$TMP/empties/d1/f2"
( cd "$TMP" && "$Z7X" a e.7z empties >/dev/null ) && ok "create" || bad "create"
mkdir "$TMP/x3"
( cd "$TMP/x3" && "$Z7X" x ../e.7z >/dev/null ) && ok "extract" || bad "extract"
compare_trees "$TMP/empties" "$TMP/x3/empties" && ok "roundtrip keeps tree shape" ||
  bad "roundtrip keeps tree shape"

banner "unicode file names"
"$Z7X" l "$TMP/s.7z" | grep -q '中文名' && ok "utf-8 name listed" || bad "utf-8 name listed"
[ -f "$TMP/x1/data/sub/中文名.txt" ] && ok "utf-8 name extracted" || bad "utf-8 name extracted"

banner "duplicate content (deduplication of identical streams)"
ls "$TMP/x1/data/sub/" | grep -q dup.txt && ok "dup.txt present" || bad "dup.txt present"
cmp -s "$TMP/data/sub/dup.txt" "$TMP/x1/data/sub/dup.txt" && ok "dup.txt content" || bad "dup.txt content"

banner "wildcard specs"
( cd "$TMP" && "$Z7X" a w.7z 'data/*.txt' >/dev/null ) && ok "wildcard create" || bad "wildcard create"
"$Z7X" l "$TMP/w.7z" | grep -q 'data\\a.txt' && ok "wildcard keeps dir prefix" ||
  bad "wildcard keeps dir prefix"
"$Z7X" l "$TMP/w.7z" | grep -q 'sub' && bad "wildcard must not recurse" || ok "wildcard not recursive"
mkdir "$TMP/xw"
( cd "$TMP/xw" && "$Z7X" x ../w.7z >/dev/null ) && cmp -s "$TMP/data/big.txt" "$TMP/xw/data/big.txt" &&
  ok "wildcard archive extracts" || bad "wildcard archive extracts"
"$Z7X" a "$TMP/none.7z" "$TMP/data/*.zzz" >/dev/null 2>&1 && bad "unmatched mask must fail" ||
  ok "unmatched mask fails"

banner "coder coverage (new in 1.6): PPMd / BCJ2 / AES / encoded header"
"$Z7X" a -m0=PPMd "$TMP/ppmd.7z" "$TMP/data" >/dev/null 2>&1 && ok "create PPMd archive" ||
  bad "create PPMd archive"
[ -n "$REF7Z" ] && { "$REF7Z" t "$TMP/ppmd.7z" >/dev/null 2>&1 &&
  ok "official 7zz decodes our PPMd archive" || bad "official 7zz decodes our PPMd archive"; }
rm -rf "$TMP/xp" && ( cd "$TMP/xp" 2>/dev/null || mkdir -p "$TMP/xp"; cd "$TMP/xp" && "$Z7X" x ../ppmd.7z >/dev/null ) &&
  diff -r "$TMP/data" "$TMP/xp/data" >/dev/null 2>&1 && ok "PPMd roundtrip bytes identical" ||
  bad "PPMd roundtrip bytes identical"

for layout in "-m0=BCJ2 -m1=LZMA2" "-m0=BCJ2"; do
  nm=$(printf '%s' "$layout" | tr -d ' =-' )
  "$Z7X" a $layout "$TMP/$nm.7z" "$TMP/data" >/dev/null 2>&1 && ok "create BCJ2 ($layout)" ||
    bad "create BCJ2 ($layout)"
  [ -n "$REF7Z" ] && { "$REF7Z" t "$TMP/$nm.7z" >/dev/null 2>&1 &&
    ok "official 7zz decodes BCJ2 ($layout)" || bad "official 7zz decodes BCJ2 ($layout)"; }
  rm -rf "$TMP/x$nm" && mkdir -p "$TMP/x$nm" && ( cd "$TMP/x$nm" && "$Z7X" x "../$nm.7z" >/dev/null ) &&
    diff -r "$TMP/data" "$TMP/x$nm/data" >/dev/null 2>&1 && ok "BCJ2 roundtrip ($layout)" ||
    bad "BCJ2 roundtrip ($layout)"
done

"$Z7X" a -mhc=on "$TMP/hc.7z" "$TMP/data" >/dev/null 2>&1 && ok "create -mhc=on" || bad "create -mhc=on"
[ -n "$REF7Z" ] && { n=$("$REF7Z" l "$TMP/hc.7z" 2>/dev/null | grep -c "a.txt") &&
  [ "$n" -ge 1 ] && ok "official 7zz lists -mhc=on archive" || bad "official 7zz lists -mhc=on archive"; }
"$Z7X" l "$TMP/hc.7z" >/dev/null 2>&1 && ok "our reader lists -mhc=on archive" || bad "our reader lists -mhc=on archive"

"$Z7X" a -pSEC -mhe=on "$TMP/mhe.7z" "$TMP/data" >/dev/null 2>&1 && ok "create -mhe=on" || bad "create -mhe=on"
[ -n "$REF7Z" ] && { "$REF7Z" t -pSEC "$TMP/mhe.7z" >/dev/null 2>&1 &&
  ok "official 7zz decodes -mhe=on" || bad "official 7zz decodes -mhe=on"; }
rm -rf "$TMP/xmhe" && mkdir -p "$TMP/xmhe" && ( cd "$TMP/xmhe" && "$Z7X" x -pSEC "../mhe.7z" >/dev/null ) &&
  diff -r "$TMP/data" "$TMP/xmhe/data" >/dev/null 2>&1 && ok "-mhe roundtrip bytes identical" ||
  bad "-mhe roundtrip bytes identical"

banner "volumes (-v), stdin (-si), threads (-mmt)"
"$Z7X" a -v1k "$TMP/vol.7z" "$TMP/data" >/dev/null 2>&1 && ok "create split volumes" || bad "create split volumes"
[ -f "$TMP/vol.7z.001" ] && [ -f "$TMP/vol.7z.002" ] && ok "parts are named .001/.002" ||
  bad "parts are named .001/.002"
"$Z7X" t "$TMP/vol.7z.001" >/dev/null 2>&1 && ok "test across volumes" || bad "test across volumes"
rm -rf "$TMP/xvol" && mkdir -p "$TMP/xvol" && ( cd "$TMP/xvol" && "$Z7X" x ../vol.7z.001 >/dev/null ) &&
  diff -r "$TMP/data" "$TMP/xvol/data" >/dev/null 2>&1 && ok "volume set roundtrip" || bad "volume set roundtrip"
[ -n "$REF7Z" ] && { "$REF7Z" t "$TMP/vol.7z.001" >/dev/null 2>&1 &&
  ok "official 7zz reads our volume set" || bad "official 7zz reads our volume set"; }
"$Z7X" a -v0 "$TMP/bad.7z" "$TMP/data" >/dev/null 2>&1 && bad "-v0 must fail" || ok "-v0 is rejected"

cat "$TMP/data/big.txt" | "$Z7X" a "$TMP/si.7z" -si=pipe.bin >/dev/null 2>&1 &&
  ok "archive stdin with -si" || bad "archive stdin with -si"
rm -rf "$TMP/xsi" && mkdir -p "$TMP/xsi" && ( cd "$TMP/xsi" && "$Z7X" x ../si.7z >/dev/null ) &&
  cmp -s "$TMP/xsi/pipe.bin" "$TMP/data/big.txt" && ok "-si payload is byte identical" ||
  bad "-si payload is byte identical"

"$Z7X" a -mmt=2 "$TMP/mt.7z" "$TMP/data" >/dev/null 2>&1 && ok "create with -mmt=2" || bad "create with -mmt=2"
rm -rf "$TMP/xmt" && mkdir -p "$TMP/xmt" && ( cd "$TMP/xmt" && "$Z7X" x ../mt.7z >/dev/null ) &&
  diff -r "$TMP/data" "$TMP/xmt/data" >/dev/null 2>&1 && ok "-mmt roundtrip" || bad "-mmt roundtrip"

banner "long paths and multi-selection masks"
dp="$TMP/deep"
i=1
while [ $i -le 12 ]; do dp="$dp/0123456789012345678901234567890123456789"; i=$((i + 1)); done
mkdir -p "$dp" && printf 'deep\n' > "$dp/deep.txt"
if [ ${#dp} -gt 300 ]; then
  "$Z7X" a -t7z "$TMP/deep.7z" "$dp" >/dev/null 2>&1 && ok "archive a 300+ char path" || bad "archive a 300+ char path"
  rm -rf "$TMP/xdeep" && mkdir -p "$TMP/xdeep" && ( cd "$TMP/xdeep" && "$Z7X" x ../deep.7z >/dev/null 2>&1 )
  found=$(find "$TMP/xdeep" -name deep.txt 2>/dev/null | head -1)
  [ -n "$found" ] && [ "$(cat "$found")" = "deep" ] && ok "extract a 300+ char path" || bad "extract a 300+ char path"
else
  ok "long path fixture skipped"
  ok "long path fixture skipped"
fi

"$Z7X" a "$TMP/sel.7z" "$TMP/data" >/dev/null 2>&1
rm -rf "$TMP/xsel" && mkdir -p "$TMP/xsel"
( cd "$TMP/xsel" && "$Z7X" x ../sel.7z "data/a.txt" "data/sub" >/dev/null 2>&1 )
[ -f "$TMP/xsel/data/a.txt" ] && [ -d "$TMP/xsel/data/sub" ] && [ ! -f "$TMP/xsel/data/big.txt" ] &&
  ok "extract only the selected entries (mask list)" || bad "extract only the selected entries (mask list)"

banner "password switch (-p)"
"$Z7X" a -psecret "$TMP/enc.7z" "$TMP/data" >/dev/null 2>&1 && ok "-p encrypts when writing" ||
  bad "-p encrypts when writing"
"$Z7X" t -psecret "$TMP/enc.7z" >/dev/null 2>&1 && ok "our own reader takes the password" ||
  bad "our own reader takes the password"
[ -n "$REF7Z" ] && { "$REF7Z" t -psecret "$TMP/enc.7z" >/dev/null 2>&1 &&
  ok "official 7zz opens our encrypted archive" ||
  bad "official 7zz opens our encrypted archive"; }
"$Z7X" t "$TMP/enc.7z" >/dev/null 2>&1 && bad "encrypted archive must need a password" ||
  ok "encrypted archive needs a password"
"$Z7X" t "$TMP/enc.7z" -psecret >/dev/null 2>&1 && ok "our own reader opens it with the password" ||
  bad "our own reader opens it with the password"
"$Z7X" x "$TMP/s.7z" -p >/dev/null 2>&1 && bad "-p without a value must fail" ||
  ok "-p without a value fails"
"$Z7X" t "$TMP/s.7z" -psecret >/dev/null 2>&1 && ok "password on a plain archive is harmless" ||
  bad "password on a plain archive is harmless"

banner "error handling"
"$Z7X" a "$TMP/bad.7z" "$TMP/does-not-exist" >/dev/null 2>&1 && bad "missing input must fail" ||
  ok "missing input fails"
"$Z7X" t "$TMP/bad.7z" >/dev/null 2>&1 && bad "corrupt/missing archive must fail" || ok "bad archive fails"
cp "$TMP/s.7z" "$TMP/trunc.7z" && truncate -s 200 "$TMP/trunc.7z" 2>/dev/null
"$Z7X" t "$TMP/trunc.7z" >/dev/null 2>&1 && bad "truncated archive must fail" || ok "truncated archive fails"


banner "method selection (-m0 / -m1)"
for combo in "Copy" "LZMA" "LZMA2" "LZMA2:d=64k" "BCJ -m1=LZMA2" \
             "Delta:4 -m1=LZMA2" "ARM -m1=LZMA2" "ARMT -m1=LZMA2" \
             "PPC -m1=LZMA2" "SPARC -m1=LZMA2" "IA64 -m1=LZMA2" \
             "ARM64 -m1=LZMA2" "RISCV -m1=LZMA2"; do
  tag=$(printf '%s' "$combo" | tr ' =:.-' '______')
  rm -f "$TMP/mt_$tag.7z"
  # shellcheck disable=SC2086
  ( cd "$TMP" && "$Z7X" a "mt_$tag.7z" data -m0=$combo >/dev/null 2>&1 ) ||
    { bad "-m0=$combo create"; continue; }
  rm -rf "$TMP/xmt"
  mkdir "$TMP/xmt"
  ( cd "$TMP/xmt" && "$Z7X" x "../mt_$tag.7z" >/dev/null 2>&1 ) || { bad "-m0=$combo extract"; continue; }
  compare_trees "$TMP/data" "$TMP/xmt/data" && ok "-m0=$combo roundtrip" || bad "-m0=$combo roundtrip"
  if [ -n "$REF7Z" ] && [ -x "$REF7Z" ]; then
    if [ "$REF_HAS_RISCV" = 0 ] && [ "$combo" = "RISCV -m1=LZMA2" ]; then
      :   # reference 7-Zip is too old to know method 0x0B
    else
      "$REF7Z" t "$TMP/mt_$tag.7z" >/dev/null 2>&1 && ok "-m0=$combo accepted by 7-Zip" ||
        bad "-m0=$combo accepted by 7-Zip"
    fi
  fi
done

banner "exclude / include masks and list files"
( cd "$TMP" && "$Z7X" a xm.7z data -x'!*.bin' >/dev/null )
"$Z7X" l "$TMP/xm.7z" | grep -q 'rand.bin' && bad "-x! drops matching files" || ok "-x! drops matching files"
"$Z7X" l "$TMP/xm.7z" | grep -q 'a.txt' && ok "-x! keeps other files" || bad "-x! keeps other files"
( cd "$TMP" && "$Z7X" a im.7z data -i'!*.txt' >/dev/null )
"$Z7X" l "$TMP/im.7z" | grep -q 'rand.bin' && bad "-i! keeps only matches" || ok "-i! keeps only matches"
"$Z7X" l "$TMP/im.7z" | grep -q 'big.txt' && ok "-i! keeps matching files" || bad "-i! keeps matching files"
printf 'data/a.txt\ndata/big.txt\n' > "$TMP/list.txt"
( cd "$TMP" && "$Z7X" a lf.7z @list.txt >/dev/null ) && ok "@listfile create" || bad "@listfile create"
"$Z7X" l "$TMP/lf.7z" | grep -q 'a.txt' && ok "@listfile stored entries" || bad "@listfile stored entries"

banner "machine readable listing and stdout extraction"
"$Z7X" l "$TMP/s.7z" -slt > "$TMP/slt.txt"
grep -q '^Path = ' "$TMP/slt.txt" && ok "-slt prints Path" || bad "-slt prints Path"
grep -q '^CRC = ' "$TMP/slt.txt" && ok "-slt prints CRC" || bad "-slt prints CRC"
grep -q '^Block = ' "$TMP/slt.txt" && ok "-slt prints Block" || bad "-slt prints Block"
"$Z7X" x "$TMP/lf.7z" -so > "$TMP/so.bin" 2>/dev/null
head -c 11 "$TMP/so.bin" | grep -q 'hello world' && ok "-so writes payload to stdout" || bad "-so writes payload to stdout"

banner "source deletion (-sdel)"
mkdir -p "$TMP/sdel" && printf 'delete me\n' > "$TMP/sdel/d.txt"
( cd "$TMP/sdel" && "$Z7X" a ../sd.7z d.txt -sdel >/dev/null )
[ -f "$TMP/sdel/d.txt" ] && bad "-sdel removes the source" || ok "-sdel removes the source"
"$Z7X" l "$TMP/sd.7z" | grep -q 'd.txt' && ok "-sdel archive keeps the entry" || bad "-sdel archive keeps the entry"

banner "archive update / delete / rename (u d rn)"
rm -rf "$TMP/up" && mkdir -p "$TMP/up/tree"
printf 'one\n' > "$TMP/up/tree/one.txt"
printf 'two\n' > "$TMP/up/tree/two.txt"
( cd "$TMP/up" && "$Z7X" a u.7z tree >/dev/null )
printf 'one changed\n' > "$TMP/up/tree/one.txt"
printf 'three\n' > "$TMP/up/tree/three.txt"
( cd "$TMP/up" && "$Z7X" u u.7z tree >/dev/null ) && ok "u returns success" || bad "u returns success"
"$Z7X" l "$TMP/up/u.7z" | grep -q 'three.txt' && ok "u adds new files" || bad "u adds new files"
rm -rf "$TMP/xu" && mkdir "$TMP/xu"
( cd "$TMP/xu" && "$Z7X" x ../up/u.7z >/dev/null )
cmp -s "$TMP/up/tree/one.txt" "$TMP/xu/tree/one.txt" && ok "u stores the changed content" || bad "u stores the changed content"
( cd "$TMP/up" && "$Z7X" d u.7z 'tree\two.txt' >/dev/null ) && ok "d returns success" || bad "d returns success"
"$Z7X" l "$TMP/up/u.7z" | grep -q 'two.txt' && bad "d removes the entry" || ok "d removes the entry"
( cd "$TMP/up" && "$Z7X" rn u.7z 'tree\three.txt' 'tree\third.txt' >/dev/null ) &&
  ok "rn returns success" || bad "rn returns success"
"$Z7X" l "$TMP/up/u.7z" | grep -q 'third.txt' && ok "rn renames the entry" || bad "rn renames the entry"
if [ -n "$REF7Z" ] && [ -x "$REF7Z" ]; then
  "$REF7Z" t "$TMP/up/u.7z" >/dev/null 2>&1 && ok "7-Zip accepts the rebuilt archive" ||
    bad "7-Zip accepts the rebuilt archive"
  mkdir -p "$TMP/xr"
  ( cd "$TMP/xr" && "$REF7Z" x ../up/u.7z >/dev/null 2>&1 )
  find "$TMP/xr" -name '*third.txt' | grep -q . && ok "7-Zip sees the renamed entry" ||
    bad "7-Zip sees the renamed entry"
fi

if [ -n "$REF7Z" ] && [ -x "$REF7Z" ]; then
  banner "cross-check with official 7-Zip: $REF7Z"
  "$REF7Z" t "$TMP/s.7z" >/dev/null && ok "official 7z accepts our solid archive" ||
    bad "official 7z accepts our solid archive"
  "$REF7Z" t "$TMP/ns.7z" >/dev/null && ok "official 7z accepts our non-solid archive" ||
    bad "official 7z accepts our non-solid archive"
  "$REF7Z" t "$TMP/e.7z" >/dev/null && ok "official 7z accepts empty-only archive" ||
    bad "official 7z accepts empty-only archive"
  # content check: extract with official 7z, compare tail-by-tail (7-Zip on POSIX
  # keeps '\' in names, so compare file contents by basename instead of tree walk)
  mkdir "$TMP/ref"
  ( cd "$TMP/ref" && "$REF7Z" x ../s.7z >/dev/null )
  same=1
  for f in a.txt big.txt empty.txt sub/dup.txt sub/rand.bin; do
    base=$(basename "$f")
    found=$(find "$TMP/ref" -name "*$base" -type f | head -1)
    [ -n "$found" ] && cmp -s "$TMP/data/$f" "$found" || same=0
  done
  [ "$same" = 1 ] && ok "official 7z extracted identical bytes" || bad "official 7z extracted identical bytes"

  # reverse direction: archive made by official 7z, extracted by us
  ( cd "$TMP" && "$REF7Z" a -t7z -mx=9 ref9.7z data >/dev/null )
  mkdir "$TMP/x4"
  ( cd "$TMP/x4" && "$Z7X" x ../ref9.7z >/dev/null ) && compare_trees "$TMP/data" "$TMP/x4/data" &&
    ok "we extract official -mx=9 (LZMA2, solid, compressed header)" ||
    bad "we extract official -mx=9"
  if [ "$REF_HAS_RISCV" = 1 ]; then
    ( cd "$TMP" && "$REF7Z" a -bso0 -y -mhc=off -m0=RISCV -m1=LZMA2 refriscv.7z data >/dev/null )
    mkdir "$TMP/x6"
    ( cd "$TMP/x6" && "$Z7X" x ../refriscv.7z >/dev/null 2>&1 ) && compare_trees "$TMP/data" "$TMP/x6/data" &&
      ok "we extract official RISCV+LZMA2 chain" || bad "we extract official RISCV+LZMA2 chain"
  fi
  ( cd "$TMP" && "$REF7Z" a -bso0 -y -mhc=off -m0=PPMd refppm.7z data >/dev/null )
  mkdir "$TMP/x7"
  ( cd "$TMP/x7" && "$Z7X" x ../refppm.7z >/dev/null 2>&1 ) && compare_trees "$TMP/data" "$TMP/x7/data" &&
    ok "we extract official PPMd archive" || bad "we extract official PPMd archive"
  ( cd "$TMP" && "$REF7Z" a -t7z -mhc=off -m0=BCJ -m1=LZMA:d64k refbcj.7z data >/dev/null )
  mkdir "$TMP/x5"
  ( cd "$TMP/x5" && "$Z7X" x ../refbcj.7z >/dev/null ) && compare_trees "$TMP/data" "$TMP/x5/data" &&
    ok "we extract official BCJ+LZMA chain (-mhc=off)" || bad "we extract official BCJ+LZMA chain"

  banner "AES-256 (7zAES) decryption"
  ( cd "$TMP" && "$REF7Z" a -bso0 -y enc.7z data -psecret >/dev/null )
  "$Z7X" l "$TMP/enc.7z" >/dev/null && ok "list an encrypted archive without the password" ||
    bad "list an encrypted archive without the password"
  "$Z7X" t "$TMP/enc.7z" -psecret >/dev/null 2>&1 && ok "test an AES archive with the right password" ||
    bad "test an AES archive with the right password"
  mkdir "$TMP/xa"
  ( cd "$TMP/xa" && "$Z7X" x ../enc.7z -psecret >/dev/null 2>&1 ) && compare_trees "$TMP/data" "$TMP/xa/data" &&
    ok "extract an AES archive byte for byte" || bad "extract an AES archive byte for byte"
  "$Z7X" t "$TMP/enc.7z" >/dev/null 2>&1 && bad "refuse an AES archive without a password" ||
    ok "refuse an AES archive without a password"
  "$Z7X" t "$TMP/enc.7z" -pwrong >/dev/null 2>&1 && bad "fail on a wrong password" ||
    ok "fail on a wrong password"
  ( cd "$TMP" && "$REF7Z" a -bso0 -y encbcj.7z data -psecret -m0=BCJ -m1=LZMA2 >/dev/null )
  mkdir "$TMP/xab"
  ( cd "$TMP/xab" && "$Z7X" x ../encbcj.7z -psecret >/dev/null 2>&1 ) && compare_trees "$TMP/data" "$TMP/xab/data" &&
    ok "extract AES+BCJ+LZMA2 (three coder chain)" || bad "extract AES+BCJ+LZMA2"
  ( cd "$TMP" && "$REF7Z" a -bso0 -y encme.7z data -psecret -mhe=on >/dev/null )
  "$Z7X" l "$TMP/encme.7z" -psecret >/dev/null 2>&1 && ok "list an -mhe=on archive with the password" ||
    bad "list an -mhe=on archive with the password"
  "$Z7X" l "$TMP/encme.7z" >/dev/null 2>&1 && bad "refuse an -mhe=on archive without a password" ||
    ok "refuse an -mhe=on archive without a password"
  mkdir "$TMP/xam"
  ( cd "$TMP/xam" && "$Z7X" x ../encme.7z -psecret >/dev/null 2>&1 ) && compare_trees "$TMP/data" "$TMP/xam/data" &&
    ok "extract an -mhe=on archive with the password" || bad "extract an -mhe=on archive with the password"
else
  printf '\n  (skipping official 7-Zip cross-checks: set REF7Z=/path/to/7zz)\n'
fi

banner "read only containers (zip/tar/gz/bz2/xz/lzma/iso/001)"

# Fixtures are built with the Python standard library so this section runs on a
# bare CI box without any reference binary.
mkdir -p "$TMP/fx"
python3 - "$TMP/fx" <<'PY'
import bz2, gzip, io, lzma, os, struct, sys, tarfile, zipfile

out = sys.argv[1]
src = os.path.join(out, "src")
os.makedirs(os.path.join(src, "sub"), exist_ok=True)
os.makedirs(os.path.join(src, "empty_dir"), exist_ok=True)
open(os.path.join(src, "a.txt"), "w").write("hello world\n")
open(os.path.join(src, "sub", "b.txt"), "w").write("second file\n")
open(os.path.join(src, "empty.txt"), "w").close()
blob = bytes((i * 7 + i // 251) & 0xFF for i in range(200000))
open(os.path.join(src, "sub", "rand.bin"), "wb").write(blob)

def walk(base):
    for root, dirs, files in os.walk(base):
        for f in files:
            p = os.path.join(root, f)
            yield os.path.relpath(p, base).replace(os.sep, "/"), open(p, "rb").read()

# zip (stored + deflate)
with zipfile.ZipFile(os.path.join(out, "f.zip"), "w", zipfile.ZIP_DEFLATED) as z:
    for name, data in walk(src):
        z.writestr(name, data)
# tar and the two-layer compressed tars
with tarfile.open(os.path.join(out, "f.tar"), "w") as t:
    t.add(src, arcname="src")
raw = open(os.path.join(out, "f.tar"), "rb").read()
open(os.path.join(out, "f.tar.gz"), "wb").write(gzip.compress(raw))
open(os.path.join(out, "f.tar.bz2"), "wb").write(bz2.compress(raw))
open(os.path.join(out, "f.tar.xz"), "wb").write(lzma.compress(raw))
# single file streams
text = b"7zx single stream payload\n" * 1000
open(os.path.join(out, "f.gz"), "wb").write(gzip.compress(text))
open(os.path.join(out, "f.bz2"), "wb").write(bz2.compress(text))
open(os.path.join(out, "f.xz"), "wb").write(lzma.compress(text))
open(os.path.join(out, "f.lzma"), "wb").write(
    lzma.compress(text, format=lzma.FORMAT_ALONE))
open(os.path.join(out, "f.z"), "wb").write(b"")   # placeholder, not tested

# a minimal ISO9660 image (see docs/DESIGN.md: PVD + terminator + path tables)
def _pad(b, n):
    return b + b"\0" * ((n - len(b) % n) % n)

def _dirrec(name, lba, size, flags, date7):
    nb = name if name in (b"\x00", b"\x01") else name + b";1"
    L = 33 + len(nb) + (len(nb) % 2)
    r = bytearray(L)
    r[0] = L
    r[2:6] = struct.pack("<I", lba)
    r[6:10] = struct.pack(">I", lba)
    r[10:14] = struct.pack("<I", size)
    r[14:18] = struct.pack(">I", size)
    r[18:25] = date7
    r[25] = flags
    r[28:30] = struct.pack("<H", 1)
    r[30:32] = struct.pack(">H", 1)
    r[32] = len(nb)
    r[33:33 + len(nb)] = nb
    return bytes(r)

date7 = bytes([126, 12, 25, 22, 0, 0, 0])
blk = 2048
root_lba, sub_lba = 20, 21
root = _dirrec(b"\x00", root_lba, blk, 2, date7) + _dirrec(b"\x01", root_lba, blk, 2, date7)
root += _dirrec(b"README.TXT", 22, len(b"Hello ISO\r\n"), 0, date7)
root += _dirrec(b"SUB", sub_lba, blk, 2, date7)
root = _pad(root, blk)
sub = _dirrec(b"\x00", sub_lba, blk, 2, date7) + _dirrec(b"\x01", root_lba, blk, 2, date7)
sub += _dirrec(b"A.TXT", 23, len(b"nested\r\n"), 0, date7)
sub = _pad(sub, blk)
pvd = bytearray(blk)
pvd[0] = 1
pvd[1:6] = b"CD001"
pvd[6] = 1
pvd[8:40] = b"7ZX".ljust(32)
pvd[40:72] = b"7ZXTEST".ljust(32)
pvd[80:88] = struct.pack("<I", 24) + struct.pack(">I", 24)
pvd[120:124] = struct.pack("<H", 1) + struct.pack(">H", 1)
pvd[124:128] = struct.pack("<H", 1) + struct.pack(">H", 1)
pvd[128:132] = struct.pack("<H", blk) + struct.pack(">H", blk)
pvd[156:190] = _dirrec(b"\x00", root_lba, blk, 2, date7)[:34]
term = bytearray(blk)
term[0] = 255
term[1:6] = b"CD001"
term[6] = 1
img = bytearray()
img += b"\0" * (16 * blk)
img += pvd + term
img += _pad(struct.pack("<BBIBHI", 1, 0, root_lba, 1, 0, 0), blk)
img += _pad(struct.pack(">BBIBHI", 1, 0, root_lba, 1, 0, 0), blk)
img += root + sub
img += _pad(b"Hello ISO\r\n", blk) + _pad(b"nested\r\n", blk)
open(os.path.join(out, "f.iso"), "wb").write(bytes(img))
PY

for fmt in zip tar tar.gz tar.bz2 tar.xz; do
  "$Z7X" l "$TMP/fx/f.$fmt" >/dev/null 2>&1 && ok "list f.$fmt" || bad "list f.$fmt"
  rm -rf "$TMP/xf"; mkdir -p "$TMP/xf"
  ( cd "$TMP/xf" && "$Z7X" x "../fx/f.$fmt" >/dev/null 2>&1 )
  same=1
  for f in a.txt empty.txt sub/b.txt sub/rand.bin; do
    got=$(find "$TMP/xf" -name "$(basename "$f")" -type f | head -1)
    [ -n "$got" ] && cmp -s "$TMP/fx/src/$f" "$got" || same=0
  done
  [ "$same" = 1 ] && ok "extract f.$fmt byte for byte" || bad "extract f.$fmt byte for byte"
done

for fmt in gz bz2 xz lzma; do
  "$Z7X" l "$TMP/fx/f.$fmt" >/dev/null 2>&1 && ok "list f.$fmt" || bad "list f.$fmt"
  rm -rf "$TMP/xs"; mkdir -p "$TMP/xs"
  ( cd "$TMP/xs" && "$Z7X" x "../fx/f.$fmt" >/dev/null 2>&1 )
  got=$(cat "$TMP/xs/f" 2>/dev/null | wc -c | tr -d ' ')
  [ "$got" = 26000 ] && ok "extract f.$fmt (26000 bytes)" || bad "extract f.$fmt ($got bytes)"
done

"$Z7X" l "$TMP/fx/f.iso" >/dev/null 2>&1 && ok "list f.iso" || bad "list f.iso"
rm -rf "$TMP/xi"; mkdir -p "$TMP/xi"
if ( cd "$TMP/xi" && "$Z7X" x "../fx/f.iso" >/dev/null 2>&1 ) &&
   [ "$(tr -d "\r\n" < "$TMP/xi/SUB/A.TXT" 2>/dev/null)" = "nested" ]; then
  ok "extract f.iso (nested SUB/A.TXT)"
else
  bad "extract f.iso (nested SUB/A.TXT)"
fi

# .001 volumes: split a real 7z and make sure it is joined and read back
if command -v split >/dev/null 2>&1; then
  cp "$TMP/s.7z" "$TMP/fx/v.7z"
  ( cd "$TMP/fx" && split -b 100000 -d -a 3 v.7z v.7z. && rm -f v.7z )
  first=$(ls "$TMP/fx"/v.7z.001 2>/dev/null)
  if [ -n "$first" ]; then
    "$Z7X" l "$TMP/fx/v.7z.001" >/dev/null 2>&1 &&
      ok "list a 7z split into .001 volumes" || bad "list a 7z split into .001 volumes"
    rm -rf "$TMP/xv"; mkdir -p "$TMP/xv"
    ( cd "$TMP/xv" && "$Z7X" x "../fx/v.7z.001" >/dev/null 2>&1 ) &&
      compare_trees "$TMP/data" "$TMP/xv/data" &&
      ok "extract across .001 volumes" || bad "extract across .001 volumes"
  fi
fi

banner "read only containers (cab / zstd / rar / lzh / ar / cpio / .Z)"

# These archives are embedded so the suite stays self contained: one cabinet,
# one Zstandard frame, one RAR 4 archive and one LHA archive.  The expected
# digests are sha256 of the extracted files concatenated in name order.
mkdir -p "$TMP/fx2"
python3 - "$TMP/fx2" <<'FIXTURES'
import base64, os, sys
out = sys.argv[1]
blobs = {
"CAB": "TVNDRgAAAAD9AAAAAAAAACwAAAAAAAAAAwEBAAIAAAAiBgAAXgAAAAEAAABNAAAAAAAAAAAAbCK6WSAAaGVsbG8uYwBKAAAATQAAAAAAbCLnWSAAd2VsY29tZS5jAL1apjCXAJcAI2luY2x1ZGUgPHN0ZGlvLmg+DQoNCnZvaWQgbWFpbih2b2lkKQ0Kew0KICAgIHByaW50ZigiSGVsbG8sIHdvcmxkIVxuIik7DQp9DQojaW5jbHVkZSA8c3RkaW8uaD4NCg0Kdm9pZCBtYWluKHZvaWQpDQp7DQogICAgcHJpbnRmKCJXZWxjb21lIVxuIik7DQp9DQoNCg==",
"LZH": "JsAtbGhkLQAAAAAAAAAAAEgi7BAABGRpclwAAFUAgVEBAOhB6QPpAyf4LWxoZC0AAAAAAAAAAABIIuwQAAVkaXIyXAAAVQCBUQEA7UHpA+kDOHwtbGhkLQAAAAAAAAAAAUgj7BAAFmRpcjJcc3ltbGluazF8Li5cZmlsZTEAAFUAAqMCAO2h6QPpAzh+LWxoZC0AAAAAAAAAAAFII+wQABZkaXIyXHN5bWxpbmsyfC4uXGZpbGUyAABVAAKjAgDtoekD6QMnvS1saDUtIgAAADwAAAAASCLsIAAFZmlsZTGk51UAgVEBAKSB6QPpAwAYQm5pxeP6AdNaHeZFDCwFqB8joQCPnlEMO3WmtzkFK/UnQS1saDUtIgAAAE4AAAAASCLsIAAFZmlsZTLVFVUAgVEBALaB6QPpAwAYQm5px2P6AdOaHOZFDCwFqN8LoQCPHlEMO3WmtzkFK/0A",
"RAR": "UmFyIRoHAM+QcwAADQAAAAAAAACWn3QgkEMAEAAAABAAAAAC8RLWl2xhEj8UMBAAIAAAAHRlc3RkaXJcdGVzdC50eHTwv1PhC3VhEj/Dmn91YRI/w5p/dGVzdCB0ZXh0IGZpbGUNCkOCdCCQOwAQAAAAEAAAAALxEtaXbGESPxQwCAAgAAAAdGVzdC50eHSwv1PhC2NhEj/jnQZsYRI/U+ELdGVzdCB0ZXh0IGZpbGUNCo7NdCCQQwC5AQAAuQEAAAI311xbx2ESPxQwEAAgAAAAdGVzdHNob3J0Y3V0Lmxua/D/43kXuGESP7MCBF1MFz+yiYlMAAAAARQCAAAAAADAAAAAAAAARpsAAAAgAAAAY72qb8FdzAHTPjqDwV3MAVP/0XnBXcwBEAAAAAAAAAABAAAAAAAAAAAAAAAAAAAAQgBAADIAEAAAABI/bYEgAHRlc3QudHh0AAAoAAMABADvvhI/ZIESP22BFAAAAHQAZQBzAHQALgB0AHgAdAAAABgAAABfAAAAHAAAAAEAAAAcAAAALQAAAAAAAABeAAAAEQAAAAMAAABbsOEkEAAAAABDOlxEb2N1bWVudHMgYW5kIFNldHRpbmdzXG93bmVyXERlc2t0b3BcdGVzdC50eHQAAAoALgBcAHQAZQBzAHQALgB0AHgAdAAnAEMAOgBcAEQAbwBjAHUAbQBlAG4AdABzACAAYQBuAGQAIABTAGUAdAB0AGkAbgBnAHMAXABvAHcAbgBlAHIAXABEAGUAcwBrAHQAbwBwAGAAAAADAACgWAAAAAAAAAB3aW54cC1kZXYAAAAAAAAA/B5Q+DAd5E277Sy5lcJZObTdVqGzyeARntQIACcOGcX8HlD4MB3kTbvtLLmVwlk5tN1WobPJ4BGe1AgAJw4ZxQAAAADFAXTgkDoAAAAAAAAAAAACAAAAAHVhEj8UMAcAEAAAAHRlc3RkaXLw/8Oaf3FhEj+TUXyBThc/WEEWKqx04JA/AAAAAAAAAAAAAgAAAAB5YRI/FDAMABAAAAB0ZXN0ZW1wdHlkaXKw/wPNYnlhEj8DzWKmThc/rRcyxD17AEAHAA==",
"ZST": "KLUv/SQs5QAAsDd6eCB6c3RhbmRhcmQgcGF5bG9hZAoBAFKZTTJGpWQ=",
"CPIO": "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",
"ZD": "H52QN/TgAeFCCwgyZca8QSgHhJk0eOjUkVNGQcCBBQ8mXFim4cOIEyteJGgQoUKGDiFKpGhRIEmNJzumBMlyZEaTHD2qDNkSY8mNKD+uFOnyJlCZQnna/BlTJ02iPmHmnDm050ucQXfWLMp0atKtUbEi1VoR",
}
for k, v in blobs.items():
    open(os.path.join(out, "b." + k.lower()), "wb").write(base64.b64decode(v))
FIXTURES

check_container() {
  name=$1 expect=$2
  "$Z7X" l "$TMP/fx2/b.$name" >/dev/null 2>&1 &&
    ok "list b.$name" || { bad "list b.$name"; return; }
  rm -rf "$TMP/xc"; mkdir -p "$TMP/xc"
  ( cd "$TMP/xc" && "$Z7X" x "../fx2/b.$name" >/dev/null 2>&1 ) ||
    { bad "extract b.$name"; return; }
  got=$(cd "$TMP/xc" && find . -type f | sort | while read -r p; do cat "$p"; done | sha256sum | cut -d' ' -f1)
  [ "$got" = "$expect" ] && ok "extract b.$name byte for byte" || bad "extract b.$name ($got)"
}

check_container cab 0187d1e1e7e6c849a7001f328e79dad05e1861501c45529f0380f2a4b9c01888
check_container lzh 6d7e4848dd49a85c03214c3642513f8faf9aafc350772627762555df79016b43
check_container rar 6ec9d51a2245725016cd9afe1b61517c11707601eee9732e856263c0f2ffcbdf
check_container zst 5da36bd7c4c6987eb1f78f44a2e85e3bf0f938dc7901ec9dcf283802add410eb
check_container cpio e873236a172aab2a0794b8b873a83a25d6847c3e6b82426b306f3b804813da2c
check_container zd e85103bd6936de9685a32d1bfb7e3cd0b5f5767d8b667cb7d52414df79bdab93

# ar (also what .deb and .a files are)
printf 'ar member one\n' > "$TMP/fx2/one.txt"
printf 'ar member two\n' > "$TMP/fx2/two.txt"
if command -v ar >/dev/null 2>&1; then
  ( cd "$TMP/fx2" && ar rc b.ar one.txt two.txt ) >/dev/null 2>&1
  "$Z7X" l "$TMP/fx2/b.ar" >/dev/null 2>&1 && ok "list b.ar" || bad "list b.ar"
  rm -rf "$TMP/xa"; mkdir -p "$TMP/xa"
  if ( cd "$TMP/xa" && "$Z7X" x "../fx2/b.ar" >/dev/null 2>&1 ) &&
     cmp -s "$TMP/fx2/one.txt" "$TMP/xa/one.txt" &&
     cmp -s "$TMP/fx2/two.txt" "$TMP/xa/two.txt"; then
    ok "extract b.ar byte for byte"
  else
    bad "extract b.ar byte for byte"
  fi
fi

# --- LHA family: the old methods (1.11.0) --------------------------------
# These six streams are real archives produced by lha/lharc/LHARK/PMarc/UNLHA32
# in the 1990s, kept in tests/fixtures (see the README there).  They are the
# only way to keep the adaptive-Huffman, LArc, PMarc and LHARK decoders honest:
# 7-Zip itself cannot read any of them.
check_lzh_fixture() {
  f=$1 expect=$2 what=$3
  [ -f "$FIX/$f" ] || { ok "skip $f (fixture not in this checkout)"; return; }
  "$Z7X" l "$FIX/$f" >/dev/null 2>&1 || { bad "list $f"; return; }
  rm -rf "$TMP/xl"; mkdir -p "$TMP/xl"
  ( cd "$TMP/xl" && "$Z7X" x "$FIX/$f" >/dev/null 2>&1 ) ||
    { bad "extract $f ($what)"; return; }
  got=$(cd "$TMP/xl" && find . -type f | sort | while read -r p; do cat "$p"; done | sha256sum | cut -d' ' -f1)
  [ "$got" = "$expect" ] && ok "extract $f ($what)" || bad "extract $f ($what) ($got)"
}
FIX="$ROOT/tests/fixtures"
check_lzh_fixture lh1.lzh 8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643 "-lh1- adaptive Huffman, 4 KB window"
check_lzh_fixture lz5.lzh 8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643 "-lz5- LArc, 4 KB ring"
check_lzh_fixture lzs.lzh 8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643 "-lzs- LArc, 2 KB ring"
check_lzh_fixture pm2.lzh 891ff81846fa2544373b4eec884593050069973c9be6771ed279959721aee739 "-pm2- PMarc"
check_lzh_fixture lhx.lzh 8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643 "-lhx- UNLHA32, 256 KB window"
check_lzh_fixture lk7.lzh 8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643 "-lk7- LHARK, 64 KB window"

# --- RAR 5: container plus the stored members (1.12.0) -------------------
# Built here rather than shipped: the writer below only emits `-m0` members, so
# the archive exercises the RAR 5 header parser (varints, per-block CRC, UTF-8
# names, directory entries) without needing a licensed RAR binary.
mkdir -p "$TMP/fx5"
python3 - "$TMP/fx5/r5.rar" <<'RAR5'
import struct, sys, zlib

def vint(n):
    out = bytearray()
    while True:
        b = n & 0x7f
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)

def block(htype, flags, body, data=b""):
    h = bytearray(vint(htype) + vint(flags))
    if flags & 1:
        h += vint(0)
    if flags & 2:
        h += vint(len(data))
    h += body
    hdr = bytes(h)
    size = vint(len(hdr))
    return struct.pack("<I", zlib.crc32(size + hdr) & 0xffffffff) + size + hdr + data

def entry(name, payload, flags, mode):
    body = bytearray()
    body += vint(flags)
    body += vint(len(payload))
    body += vint(mode)
    body += struct.pack("<I", 1700000000)
    body += struct.pack("<I", zlib.crc32(payload) & 0xffffffff)
    body += vint(0)              # method 0 = store, algo 0
    body += vint(1)              # host = unix
    body += vint(len(name)) + name
    return block(2, 2, bytes(body), data=payload)

out = bytearray(b"Rar!\x1a\x07\x01\x00")
out += block(1, 0, vint(0))
out += entry(b"subdir", b"", 0x1 | 0x2 | 0x4, 0o040755)
out += entry(b"subdir/hello.txt", b"hello rar5 store\n", 0x2 | 0x4, 0o100644)
out += entry(b"empty.txt", b"", 0x2 | 0x4, 0o100644)
out += block(5, 0, vint(0))
open(sys.argv[1], "wb").write(bytes(out))
RAR5

"$Z7X" l "$TMP/fx5/r5.rar" >/dev/null 2>&1 && ok "list rar5 (store)" || bad "list rar5 (store)"
rm -rf "$TMP/x5"; mkdir -p "$TMP/x5"
if ( cd "$TMP/x5" && "$Z7X" x "$TMP/fx5/r5.rar" >/dev/null 2>&1 ) &&
   [ "$(cat "$TMP/x5/subdir/hello.txt")" = "hello rar5 store" ] &&
   [ -f "$TMP/x5/empty.txt" ] && [ -d "$TMP/x5/subdir" ]; then
  ok "extract rar5 (store) byte for byte"
else
  bad "extract rar5 (store) byte for byte"
fi

banner "summary"
printf '  %d passed, %d failed (archive size %s bytes, payload %s bytes)\n' \
  "$PASS" "$FAIL" "$(wc -c < "$TMP/s.7z")" "$DATA_SIZE"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
