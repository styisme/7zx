# Changelog

版本号规则：语义化版本 `MAJOR.MINOR.PATCH`，`versionCode = MAJOR*10000 + MINOR*100 + PATCH`。
修 bug 只升 PATCH，新增功能升 MINOR，破坏兼容才升 MAJOR。

## v1.7.0 — 2026-12-25（versionCode 10700，build 10）

### 新增
- **长路径**：`Z7X_PATH_MAX` 260 → 1024；Windows 侧路径 ≥248 字符自动转 `\\?\C:\…` / `\\?\UNC\…`（先绝对化并归一化 `.`/`..`，因为该前缀不接受相对路径）；Win9x 自动跳过。覆盖 `CreateFile / DeleteFile / RemoveDirectory / MoveFile / FindFirstFile / CreateDirectory / SetFileAttributes / SetFileTime`。
- **GUI 多选**：右侧列表 `LBS_EXTENDEDSEL`，`Extract` 只解选中项，`Delete` 删全部选中项。
- **GUI 拖出**：选中项上按住左键拖出，走自写 `IDataObject`(CF_HDROP) + `IDropSource` 交给资源管理器（`src/ui/dragout.c`，GUID 本地定义，无 libuuid 依赖），先解到 `%TEMP%\7zx-drag`。

### 修复
- 掩码匹配只认 `\`，导致 `data/a.txt` 形式的条目匹配不到——`name_selected()` 增加 `norm_sep()`，两种分隔符等价。

### 测试
- 回归套件扩到 **130 项**（不带 `REF7Z` 时为 91 项），新增 300+ 字符深路径建包/解包往返。

## v1.6.0 — 2026-12-24（versionCode 10600，build 9）

### 新增
- **BCJ2 解码**：`7zDec.c` 打补丁（`/* 7zx patch: BCJ2 folders */`），认官方两种布局——单 coder 四流，以及 `LZMA2+BCJ2` 双 coder（bond `in=1 out=0`，`PackStreams={0,2,3,4}`）。
- **BCJ2 编码**：`create.c` 新增 `CBcj2In/Bcj2Init/Bcj2Step/Bcj2Read/Bcj2Free`；`CFolder` 扩成多 pack（`nPacks/packStream[4]/packSize[4]`），`CCoder` 加 `numStreams`，`put_coder` 支持 flag 0x10。`-m0=BCJ2` 单独使用时自动降级为 Copy。
- **PPMd 编码**：`-m0=PPMd [-mo=N]`，props 5 字节（order + 模型大小 LE32）。
- **写 7zAES 加密包**：`src/aes7z.c` 编码侧（`zx7z_aes_make_props` / `enc_open` / `enc_block` / `enc_close`），`ZX_MAX_CODERS` 2 → 3，`coderUnpack[3]`。
- **`-mhc=on` 头部压缩 / `-mhe=on` 加密头**：`CMemOut/CMemIn/LzmaCompressMem/BuildEncodedHeader`，`kEncodedHeader (0x17)`。
- **`-v` 分卷**：写侧 `COutStream` 加 `volLimit/volBytes/volPart/volBase` + `VolOpenNext/VolName`；读侧 `CLookStream` 按 `.NNN` 枚举跨卷拼接。命名 `<包名>.001`。
- **`-si[name]`**：stdin 落临时文件后走正常建包流程。
- **`-sfx`**：`src/sfx.c`；打包 = 复制同目录 `7zxsfs.exe` + 追加归档；桩靠"签名 + 起始头 CRC 校验"定位附加包，不依赖 PE 节表。
- **`-mmt=N`**：Makefile 拆出 `SDK_MT` 源集（编译时**不带** `-DZ7_ST`）；`src/os/win9x_compat.c` 手写 `__sync_add_and_fetch_4/__sync_sub_and_fetch_4`（`lock; xaddl`）；`zx_os_is_win9x()` 在 95/98/ME 自动回落单线程并打印提示。

### 测试
- 回归套件扩到 **125 项**，新增 PPMd 写、AES 写、`-mhc/-mhe`、BCJ2 双布局读写、分卷读写、`-si`、`-mmt`，全部带官方 `7zz` 交叉验证与往返字节比对。

## v1.5.0 — 2026-12-23（versionCode 10500，build 8）

### 新增
- **资源管理器右键菜单**（`7zxshellext.dll`）：纯 C 手写 `IShellExtInit` + `IContextMenu` + `IClassFactory`，`7zx reg` / `7zx unreg` 装卸。
- **自解压桩** `7zxsfs.exe`。
- **树形视图**：运行时动态加载 `comctl32.dll`，拿不到退回单列表平铺模式。

### 说明
- 首个对外二进制版本（`7zx-1.5.0-win32.zip`）。

## v1.0.0 — 2026-12-22（versionCode 10000，build 1）

### 新增
- 首个可运行版本：7z 建包 / 列表 / 校验 / 解包（`a l t x e`）、LZMA/LZMA2/Copy/BCJ 家族/Delta、无 CRT 的 Win32 控制台前端、Linux 主机构建用于回归测试。
