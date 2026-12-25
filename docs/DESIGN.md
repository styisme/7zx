# 移植策略与分层设计

## 为什么不是直接编译 7-Zip

7-Zip 官方源码是 C++ + 完整 CRT + Unicode（W 版）API，Win9x 上根本装不起来。官方 `History.txt` 自己写着两处事实：

- 9.30 alpha（2012-10-26）：`Minimum supported system now is Windows 2000. 7-Zip doesn't work on Windows 95/98/ME.`
- 4.32（2005-12-09）：`Bug was fixed: 7-Zip 4.31 didn't work in Windows 95`

也就是说，想覆盖 Win95，只能换一条路：**保留 7-Zip 的压缩引擎（LZMA SDK 纯 C 部分），自己写容器与前端**。`7zx` 就是这条路线的成品。

## 分层

| 层 | 来源 | 说明 |
| --- | --- | --- |
| 解码 | LZMA SDK 26.06 `7zArcIn.c` / `7zDec.c` / `LzmaDec` / `Lzma2Dec` / `Ppmd7` / `Bra*` / `Delta` / `Bcj2` | 原样 vendor，只做编译适配；`7zDec.c` 另有标 `/* 7zx patch */` 的补丁（7zAES 挂载、BCJ2 folder 布局） |
| 编码 | LZMA SDK `LzmaEnc.c` / `LzFind.c` / `Lzma2Enc.c` | 原样 vendor（默认 `-DZ7_ST` 单线程；`-mmt` 另编一套） |
| 7z 容器写入 | 自研 `src/create.c` | 签名头、PackInfo/UnpackInfo/SubStreamsInfo/FilesInfo、32 字节头回填 |
| 7z 容器读取 | 自研 `src/extract.c` + SDK 的 `7zArcIn.c` | 跨卷拼接、掩码过滤、`-so` 直出 |
| 归档操作 | 自研 `src/update.c` | `u/d/rn` 走"解包到临时树 → 改树 → 重建"，失败不动原包 |
| 加密 | 自研 `src/aes7z.c` + SDK 的 `Aes.c` / `Sha256.c` | 7zAES 属性解析、SHA-256 迭代 KDF、AES-256-CBC；C 版 SDK 缺这个 coder |
| 自解压 | 自研 `src/sfx.c` | 打包 = 复制 `7zxsfs.exe` + 追加归档；桩扫描签名并校验起始头 CRC |
| Win32 平台层 | 自研 `src/os/plat_win.c` | 只调 `kernel32.dll` 的 ANSI API，自带 memcpy/heap/argv/console，入口 `zx_win_entry` |
| 老系统兜底 | 自研 `src/os/win9x_compat.c` | `IsProcessorFeaturePresent` 自实现、`lock; xaddl` 原子操作、9x 线程回落判定 |
| 前端（控制台） | 自研 `src/main.c` | 八个命令 + 全套开关解析 |
| 前端（图形） | 自研 `src/ui/fm.c`（7-Zip 文件管理器式布局）、`src/ui/lang_*.c`、`src/ui/dragout.c` | 纯 user32 控件 + GDI 自绘进度 + 手写 `IDataObject` 拖出 |
| 桌面集成 | 自研 `src/shell/shellext.c` | 纯 C 手写 COM 的 `IContextMenu` |

## 容器写入的关键点

1. **起始头（Signature Header）32 字节**：`signature[6] + version(2) + startHeaderCRC(4) + NextHeaderOffset(8) + NextHeaderSize(8) + NextHeaderCRC(4)`。数据先写，头后写，最后 `SetFilePointer` 回偏移 0 填起始头——分卷场景下这一步必须走流对象，否则会写进第 1 卷。
2. **coder 链顺序即 folder 的 `Coders` 顺序**，`BindPairs` 串起来；BCJ2 特殊：一个 coder 四进一出，`PackStreams = {0,2,3,4}`（主输出流是 1，不占 pack）。
3. **编码头（`kEncodedHeader = 0x17`）**：头部先拼成普通 header 字节流，再用 LZMA 压成一个独立 folder 挂在数据之后；`-mhe=on` 时最外层再套一个 7zAES coder。顺序不能反——先压缩再加密。
4. **`-v` 分卷**：每个卷单独开文件句柄，流对象跨卷自动滚动；首卷需要两个句柄（一个置偏移 0 供最后回写起始头，一个 append 用），因此 `zx_open_new` 的 share 必须带 `FILE_SHARE_WRITE`。

## 为什么 GUI 在 Win95 上还能有窗口

GUI 只静态链 `user32` / `gdi32` / `comdlg32` / `shell32` 四个系统 DLL（Win95 RTM 就有），控件全是内建类（`BUTTON` / `EDIT` / `LISTBOX` / `STATIC`），**完全不碰 comctl32**：

- 树形视图 `SysTreeView32` 在 `comctl32.dll` 4.0 就存在，但初始版 Win95 不一定带 comctl32，所以**不静态导入**，运行时 `LoadLibraryA("comctl32.dll")` + `GetProcAddress("InitCommonControls")`，两个都成功才建树，否则退回单列表平铺模式。
- 进度条不是 `PROGRESS_CLASS`，而是自己注册窗口类用 GDI 画。
- 界面文字全 ASCII，避开 OEM 代码页。

## 体积与依赖对照

| 产物 | 大小 | 静态导入 |
| --- | --- | --- |
| `7zx.exe`（控制台） | 约 221 KB | `KERNEL32.dll` |
| `7zxui.exe`（图形） | 约 257 KB | `KERNEL32 / USER32 / GDI32 / COMDLG32 / SHELL32` |
| `7zxsfs.exe`（SFX 桩） | 约 211 KB | `KERNEL32.dll` |
| `7zxshellext.dll` | 约 23 KB | `KERNEL32 / USER32 / SHELL32 / ADVAPI32` |

全部无 CRT、无 comctl32 静态依赖、`i386` 指令集基线、PE 子系统 4.00。
