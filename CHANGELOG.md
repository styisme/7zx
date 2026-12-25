# Changelog

版本号规则：语义化版本 `MAJOR.MINOR.PATCH`，`versionCode = MAJOR*10000 + MINOR*100 + PATCH`。
修 bug 只升 PATCH，新增功能升 MINOR，破坏兼容才升 MAJOR。

## v1.12.0 — 2026-12-26（versionCode 11200，build 15）

补掉 1.11.0 之后剩下的三件事：UNLHA32 的 `-lhx-`、RAR 5 的容器与 store 成员，以及让新解码器真正进回归套件。

### 新增
- **`-lhx-`**（UNLHA32 的私有方法）：本质是 `-lh5-` 的 32 KB 字典撑到 **256 KB**，偏移表仍是 5 位。用 7 KB（GPL-2）与 77 KB（长文本）两份真实归档验证，解出的长度与头内 CRC16 都对上。
- **RAR 5.x 容器**（`src/fmt/fmt_rar5.c`）：8 字节签名、varint 块头、逐块 CRC32 校验、主/文件/服务/加密/结尾五种块、UTF-8 文件名、目录项、Unix 时间与数据 CRC。`-m0`（store）成员直接解出并校验 CRC；`-m1..-m5` 压缩成员、加密头给出明确提示。列表信息与 `7zz` 完全一致，store 成员解出的目录树与 `7zz` 逐字节相同。
- **测试**：套件 164 → **172 项**。新增 `tests/fixtures/` 下的 6 份 1990 年代真实归档（lh1 / lz5 / lzs / pm2 / lhx / lk7），以及一份测试脚本现搭的 RAR5 store 归档。前者是唯一能给自适应 Huffman、LArc、PMarc、LHARK 这些 `7-Zip` 都读不了的方法兜底的手段。

### 说明
- `-lh3-` 与 `-pm1-` 仍然不做：两者都找不到可用的样本或参考实现，写出来无法验证，宁可报名字。
- RAR5 的压缩引擎与 3.x 不是一套码表，属于下一阶段的工作；容器层先落地，至少 RAR5 归档现在能列、能挑 store 成员解。

## v1.11.0 — 2026-12-26（versionCode 11100，build 14）

这一版把 LHA/LZH 剩下的老方法全部补齐：`-lh1-`、`-lh2-`、`-lz5-`、`-lzs-`、`-pm2-`，再加上 LHARK 自家那个和 `-lh7-` 同名不同算法的 `-lk7-`。到此除了 `-lh3-`、`-pm1-` 这两个连样本都找不到的方法，LHA 家族已经全通。

### 新增
- **`-lh1-` / `-lh2-`**（`src/fmt/lzh1.c`）：LZSS + **自适应（FGK 式）Huffman**。树是随符号到达在原地重排的，因此叶子落在节点数组尾部、节点按频率分组成链、每个不同频率一组、根计数超过 32 K 时整树重建，全部照参考实现逐条复刻；两代方法只差窗口 4 KB / 8 KB。
- **`-lz5-` / `-lzs-`**（LArc 两代，`src/fmt/lzh1.c`）：`-lz5-` 一个控制字节管八条命令、4 KB 环窗；`-lzs-` 一位一条命令、2 KB 环窗。两者的环窗预置内容（13 字节 × 256 升序、再 256 升序、再 256 降序、128 个 0、110 个空格、18 个 0）与起始偏移都按原样还原。
- **`-pm2-`**（`src/fmt/pm2.c`，PMarc，MSX 上的 LHA 分支）：字面量不是字节本身而是 256 项「最近使用链」里的距离，LZ 步用 Huffman 表编码，表在 1 KB / 2 KB / 4 KB 以及之后每 4 KB 重建一次；8 KB 历史环初始填满空格。
- **`-lk7-`**（LHARK 的 `-lh7-`）：同一个方法名在 DOS 版 LHARK 里是 64 KB 窗口的另一套算法（拷贝长度与偏移编码都不同）。按 level 1 头里的 OS 字节 `' '` 与 `-lh7-` 组合来区分，解码走 `src/fmt/fmt_lzh.c` 里的 LHARK 分支（偏移 `((2 + code%2) << n) + low`，长度 `((4 + code%4) << n) + low + 3`）。
- **位置字母表上限**：`LZH_NPT` 26 → 64，64 KB 窗口的偏移树最多 63 个码，原先 26 的上限会把 lk7 的块头判成损坏。
- **格式嗅探**：`-pm..`、`-lk..` 开头的记录现在也被认成 LHA（原先只认 `-lh..` / `-lz..`）。

### 修复
- **LZH 窗口刷新（1.9.0 起就有的坑）**：`lzh_decode()` 原先用「已产出字节数是窗口大小的整数倍」判断刷窗，跨窗复制时会整窗丢掉（`lh5.lzh` 只出 8192 + 1708 字节）。改为窗指针转满一圈就写 sink，尾部再按 `winPos` 补残留；修后该归档与 `7zz` 逐字节一致。
- **level 2 头长度**：有些写入器把 `00 00` 终止符放在长度字段之外，真实头比字段多 2 字节。现在会顺链走一遍，若链尾落在字段后 4 字节内则以链尾为准（`h2_lh0.lzh` 之前会多拷 2 个字节到文件开头）。
- **无路径的 `-lhd-` 记录**：`h0_subdir.lzh` / `h0_subdir.lzh`（OS/2、Unix 版）开头是两条不带名字的目录记录，原先按「名称为空」直接结束，整包报 "not an LHA archive"；现在当标记跳过继续读。

### 验证
- **原始流对拍**：把 lhasa 0.4.0 的 `test/compressed/{lh1,lz5,lzs,pm2}.bin` 各自包进一个 level 0 头，解出的字节数与 CRC32 全部对上参考值（`-lh1-`/`-lz5-`/`-lzs-` 为 18092 / `0x4e46f4a1`，`-pm2-` 为 18176 / `0x8e2093a7`）。
- **归档对拍**：lhasa 测试集 150 个 `.lzh` 里，凡 `7zz` 能解的都逐字节一致（114 个）；`7zz` 解不出的（lh1/lz5/lzs/pm2/lk7 共 36 个）改用**头内 CRC16** 独立校验，128 个成员全部长度与 CRC 正确，只有符号链接（按普通文件落地）、刻意截断的 `truncated.lzh`、以及 `-lhx-`（UNLHA32 的私有方法）三类不在覆盖范围。
- **回归套件**：164 项全绿。

## v1.10.0 — 2026-12-26（versionCode 11000，build 13）

### 新增
- **cpio**（`src/fmt/fmt_cpio.c`）：newc（`070701`）、crc（`070702`）与 odc（`070707`）三种头。newc 的 4 字节名称/数据填充与 odc 的无填充都按规范处理，`TRAILER!!!` 收尾，`.cpio` 扩展名与魔数双路识别。之前文档里写的"cpio 探测"现在是真的解码：与 `7zz` 对拍 newc / crc / odc 三份样本，解出的目录树逐字节一致。
- **`.Z`**（`src/fmt/fmt_zcmp.c`，Unix compress）：自研 LZW 解码器，码宽 9→16、块模式 clear 码、LSB 优先的位打包全部照 `compress` 的位流还原；单流格式，解出名字按 `compress` 的习惯去掉 `.Z`。用 ncompress 5.x 现造的文本（1 MB）、二进制混合（30 KB）、300 KB 随机数据（必然触发 clear 与满码宽）三份样本往返逐字节一致。
- **测试**：套件 160 → **164 项**，只读容器一节新增 cpio 与 `.Z` 两个内嵌样本。

### 修复
- **cpio odc 填充**：odc 头之后既无名称填充也无数据填充（newc 才是 4 字节对齐），早先按 2 字节补位会让第二个成员起错位。
- **`.Z` 位打包**：`compress` 的码流是 **LSB 优先**并成组写入，头一版按 MSB 解，第一个码就解成 195 而不是 97。

## v1.9.0 — 2026-12-26（versionCode 10900，build 12）

这一版把 1.8.0 的「7-Zip 能开、7zx 打不开」补齐了：五种新解码器全部自研，并与官方 26.06 的 `7zz` 逐字节对拍。

### 新增
- **CAB 全方法**（`src/fmt/fmt_cab.c`）：MSCF 头、CFDATA 块与 CFFOLDER/CFFILE 目录、store / MSZIP / LZX 三种压缩。LZX 走 32 KB 目录窗口、位置槽 `dist = posbase[slot] - 2 + extra`、`nslots = winbits * 2`，x86 E8 还原按 intel 标志与 `lens[0xE8]` 判定；`src/fmt/inflate.c` 为此加了内存输入与 32 KB 预置字典（`zx_inflate_mem`）。
- **Zstandard**（`src/fmt/fmt_zstd.c`）：直接接 7-Zip 26.06 SDK 自带的 `ZstdDec.c`（BSD 3-Clause，随仓库 `third_party/lzma-sdk/C/`），新增 `XF_ZSTD` 魔数与 `.zst/.tzst` 扩展名，`.tar.zst` 一层穿透。
- **RAR 4.x**（`src/fmt/fmt_rar.c`，只读）：块头与 ADD_SIZE 解析、MSB 位流、四张 Huffman 表（LD 299 / DD 60 / LDD 17 / RD 28）、ring window 与 `WriteBuf` 语义、VM 过滤器（E8、E8E9、Itanium、Delta、RGB、Audio，靠 `code[0] == 其余字节 XOR` 与 CRC 识别）。libarchive 的 14 个官方样本里，普通归档、固实归档、多 LZSS 块、无 EOF 结尾、带过滤器、低距离重置全部与 `7zz` 输出一致。
- **LHA/LZH**（`src/fmt/fmt_lzh.c`）：级别 0/1/2 头、`-lh0-`（store）、`-lhd-` 与 `-lh4-/-lh5-/-lh6-/-lh7-`（4/8/32/64 KB 窗口的 LZSS + 静态 Huffman），扩展头链解析（UTF 名、Unix 时间、权限、MS-DOS 属性）。
- **ar / .deb / .a**（`src/fmt/fmt_ar.c`）：60 字节成员头、GNU 长名表 `//` + `/123` 引用、BSD `#1/len` 前置名、`/` 符号表跳过；`.deb` 的 `debian-binary / control.tar.* / data.tar.*` 原样列出。
- **测试**：套件 150 → **160 项**，新增「只读容器」一节，内嵌 CAB / LZH / RAR / ZST 四个小样本（base64，共约 1.5 KB），另有 ar 往返用例；校验方式是「解出的文件按名排序拼接后取 sha256」，不带 `REF7Z` 也能全绿。

### 修复
- **RAR4 文件头偏移**：`HEAD_SIZE` 已含 4 字节 `ADD_SIZE`，数据起点应为 `pos + head_size`（原先多算 4 字节，导致首个成员数据错位）。
- **RAR4 Delta 过滤器**：源游标 `sp` 必须跨通道累加，曾在每个通道重置，输出全零。
- **RAR4 过滤器写指针**：改为双缓冲 `dst = tmp + blockLen`，避免覆盖尚未读完的源数据。
- **LZH 距离还原**：头里存的是 `dist - 1`，最终距离要 `+1`（原先解出 26 字节全零）。
- **LZH level 1 数据长度**：`csize` 需减去 `total - (2 + h[0])` 的头长度。

### 说明
- **RAR5 仍未实现**：规范未公开，只做了魔数与版本号识别并给出明确提示，不会把数据当 RAR4 解出垃圾。
- **RAR 的 PPMd 成员**（`-mcpp`）与加密头依赖 unRAR 的 PPMd 模型，眼下按名字报不支持；其余 RAR4 方法全部可用。
- 只读格式一律「能看能解不能建」：建包仍然只有 7z。界面的「7-Zip」选项页、`README.md`、`docs/*` 与 `README-win.txt` 都已同步成本版本的真实能力。

## v1.8.0 — 2026-12-25（versionCode 10800，build 11）

### 新增
- **多格式只读层（`src/fmt/`）**：zip（stored/deflate/zip64 中央目录）、tar、gzip、bzip2、xz、lzma、ISO 9660（含 Joliet）以及 `.001` 分卷拼接后按内容识别内层格式；`.tar.gz` / `.tar.bz2` / `.tar.xz` 两层容器一次穿透。`l / t / x / e` 四个命令对全部格式同语义，解码器全部自研、不依赖系统 DLL。
- **图形界面重写为 7-Zip 文件管理器式**（`src/ui/fm.c`）：菜单 文件/编辑/查看/书签/工具/帮助，工具栏 添加/解压/测试/复制/移动/删除/信息，`归档:` 地址行 + 历史下拉 + `...`，五列列表、状态条「就绪 | N 个对象」，子目录进入与 `..` 回退，双击文件先解到 `%TEMP%\7zx` 再交给系统默认程序，快捷键 `Ctrl+O / F5 / Del / Ctrl+A / Ctrl+B`。
- **中英文界面**（`src/ui/lang.h`、`lang_en.c`、`lang_zh.c`）：`工具 → 选项 → 语言` 三选（自动/简体中文/English），注册表 `HKCU\Software\7zx\Lang` 记忆；中文界面下菜单栏与消息框也切到宋体 + GB2312（`SPI_SETNONCLIENTMETRICS`），系统 ANSI 代码页不是 936 时自动回退英文，避免满屏方块。
- **选项对话框 6 页**：系统 / 7-Zip（本版本可打开的扩展名、暂不支持的格式）/ 文件夹 / 编辑器 / 设置（口令）/ 语言。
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
- RAR、Zstandard、CAB-LZX 在 1.8.0 里尚未实现（1.9.0 已补齐，见上）。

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
