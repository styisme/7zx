# Changelog

版本号规则：语义化版本 `MAJOR.MINOR.PATCH`，`versionCode = MAJOR*10000 + MINOR*100 + PATCH`。
修 bug 只升 PATCH，新增功能升 MINOR，破坏兼容才升 MAJOR。

## v1.8.0 — 2026-12-25（versionCode 10800，build 11）

### 新增
- **多格式只读层（`src/fmt/`）**：zip（stored/deflate/zip64 中央目录）、tar、gzip、bzip2、xz、lzma、ISO 9660（含 Joliet）以及 `.001` 分卷拼接后按内容识别内层格式；`.tar.gz` / `.tar.bz2` / `.tar.xz` 两层容器一次穿透。`l / t / x / e` 四个命令对全部格式同语义，解码器全部自研、不依赖系统 DLL。
- **图形界面重写为 7-Zip 文件管理器式**（`src/ui/fm.c`）：菜单 文件/编辑/查看/书签/工具/帮助，工具栏 添加/解压/测试/复制/移动/删除/信息，`归档:` 地址行 + 历史下拉 + `...`，五列列表、状态条「就绪 | N 个对象」，子目录进入与 `..` 回退，双击文件先解到 `%TEMP%\7zx` 再交给系统默认程序，快捷键 `Ctrl+O / F5 / Del / Ctrl+A / Ctrl+B`。
- **中英文界面**（`src/ui/lang.h`、`lang_en.c`、`lang_zh.c`）：`工具 → 选项 → 语言` 三选（自动/简体中文/English），注册表 `HKCU\Software\7zx\Lang` 记忆；中文界面下菜单栏与消息框也切到宋体 + GB2312（`SPI_SETNONCLIENTMETRICS`），系统 ANSI 代码页不是 936 时自动回退英文，避免满屏方块。
- **选项对话框 6 页**：系统 / 7-Zip（本版本可打开的扩展名、明确不支持的 RAR / Zstandard / CAB-LZX）/ 文件夹 / 编辑器 / 设置（口令）/ 语言。
- **打开对话框过滤器**：按 `OPENFILENAME` 的 `描述\0掩码\0…\0\0` 正确拼装，默认列出全部支持的归档。

### 修复
- **Win32 列目录崩溃**：`xf_cli_try` 的 `l` 分支把 7 个 NULL 传给 `zx_ft_to_parts()`，Windows 侧实现会写穿空指针（宿主实现恰好容忍），现在改为正常取日期时间并补零打印。
- **zip DOS 时间差 369 年**：`xf_dos_time()` 在"从 1601 年起的秒数"上又加了一次 1970 纪元偏移，日期显示成 2395 年；去掉重复偏移。
- **单文件流显示全名**：`.lzma` / `.bz2` / `.gz` 等只保留去掉压缩后缀的名字（`l.lzma → l`），与 7-Zip 一致。
- **选项对话框「确定」按钮显示成 `7zx`**：`S_OK` 与 `objbase.h` 的 `S_OK` 宏（HRESULT 0）撞名，`g_T[S_OK]` 实际取到 `g_T[0]`；枚举改名为 `S_OK_BTN` / `S_CANCEL_BTN`。
- **打开归档后标题不更新**：`open_archive()` 补 `update_title()`。

### 测试
- 回归套件 **130 → 150 项**：新增「只读容器」一节，用 Python 标准库现造 zip / tar / tar.gz / tar.bz2 / tar.xz / gz / bz2 / xz / lzma / ISO9660 镜像并逐字节比对解包结果，另加 `.001` 分卷拼接（不带 `REF7Z` 也可全绿）。

### 说明
- RAR、Zstandard、CAB-LZX 仍不做：unRAR 许可证禁止把其代码用于其他解压器，RAR5 规范未公开；后两者属体积/复杂度取舍，界面与文档均已写明。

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
