**简体中文** | [English](README_EN.md)

# 7zx

> 7-Zip 引擎的 Win32 原生移植。**四个文件、一个 220 KB 的 EXE，从 Windows 95 一路跑到 Windows 11**，不装 .NET、不装 VC++ 运行库、不带 CRT——内核是 7-Zip 官方 LZMA SDK 26.06 的纯 C 引擎，外壳是自己写的 7z 容器读写与古典 Win32 界面。

[![Build win32](https://github.com/styisme/7zx/actions/workflows/build.yml/badge.svg)](https://github.com/styisme/7zx/actions/workflows/build.yml)
[![Version](https://img.shields.io/badge/version-1.8.0-512BD4)]()
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Made with AI](https://img.shields.io/badge/made%20with-AI-FF6B6B)](docs/AI_DISCLOSURE.md)
[![Platform](https://img.shields.io/badge/platform-Windows%2095%20~%2011-brightgreen)]()

---

## ⚠️ AI 生成声明

> **本项目在开发过程中大量使用大型语言模型辅助生成，人类负责需求、真机验证、审阅与发布。**
>
> 详细范围与已知风险见 [docs/AI_DISCLOSURE.md](docs/AI_DISCLOSURE.md)；本项目遵循 [AI 开发规范](https://github.com/styisme/ai-development-guidelines)。

---

## 📦 版本与来源

当前版本：**v1.8.0**（`versionCode 10800`，版本号唯一来源为 [CHANGELOG.md](CHANGELOG.md) 与 `VERSION`，由 `build/version_gen.py` 注入源码、PE 资源、标题栏与 `-version` 输出）。

**基于官方 7-Zip 26.06 的引擎移植**：压缩解码内核原样 vendor 官方 LZMA SDK 26.06 的 C 源码（`third_party/lzma-sdk/C/`），7z 容器的写入器、解包器、命令行前端、图形界面、自解压桩与资源管理器扩展全部自研。

本项目是**独立实现**，不是 7-Zip 的分支，也没有复制 7-Zip 官方 C++ 应用源码（那部分是 LGPL 且依赖 Unicode API 与现代 CRT）；仅在**文件格式**层面与 7-Zip 互通，详见 [LICENSE-7Zip.md](LICENSE-7Zip.md)。同族项目见 [XPSend](https://github.com/styisme/xpsend)（LocalSend 协议的 Win32 实现），两者共享"无 CRT、Win95 起跳"的工程思路，代码互不依赖。

---

## ✨ 核心特性

### 🗜️ 压缩与格式
- **7z 格式全链路**：建包、追加、更新、删除、改名、列目录、校验、解包、解到 stdout，全部自己写容器——`a l t x e u d rn` 八个命令对齐官方命令行语义。
- **编码方法**：Copy、LZMA、LZMA2、PPMd，以及 BCJ2（`-m0=BCJ2`，官方两种 folder 布局逐字段一致）。
- **过滤器全家桶**：BCJ(x86)、ARM、ARMT、PPC、SPARC、IA64、ARM64、**RISCV**（26.06 新增）、Delta，可与 LZMA/LZMA2 任意串联，`.exe/.dll` 还能按扩展名自动挑 BCJ。
- **固实与非固实**：默认固实块，`-ms=off` 回到逐文件；`-mx=0/1/5/9` 与 `-md/-mfb/-mc/-mo` 全部生效。
- **自建包必过官方校验**：每一档方法矩阵都用官方 26.06 的 `7zz t` 交叉验过，解出的字节与原始树逐字节一致。

### 📂 只读打开（7-Zip 能开的常见格式）
- **ZIP**（stored / deflate / zip64 中央目录，zipcrypto 与 AES 加密会明确报"不支持"）、**TAR**、**gzip(.gz/.tgz)**、**bzip2(.bz2/.tbz/.tbz2)**、**xz(.xz/.txz)**、**lzma**、**Zstandard(.zst/.tzst)**、**ISO 9660**（含 Joliet 名）、**CAB**、**RAR 4.x**（只读）、**LHA/LZH**、**ar / .deb / .a**、**cpio**（newc / crc / odc）、**`.Z`**（Unix compress）、**`.001` 分卷**（自动拼接后按内容识别内层格式）。
- **CAB 全方法**：store、MSZIP（32 KB 预置字典的 deflate）与 LZX（含 x86 E8 还原、32 KB 帧），多文件夹、多文件切流都按 CFDATA 顺序还原；Quantum 压缩只在 1997 年几个安装包里出现过，遇到会报名字。
- **RAR 4.x**：容器层（MAIN/FILE/ENDARC、ADD_SIZE、目录与属性）、Huffman+LZSS 解码器、VM 过滤器（E8/E8E9、Itanium、Delta、RGB、Audio）全部自研；固实与普通归档都能出正确字节（14 个 libarchive 官方样本逐一与 7-Zip 26.06 对拍）。**RAR 5.x** 的容器层（varint 块、逐块 CRC32、UTF-8 名、目录项、服务头跳过、加密头识别）已能解析，`-m0`（store）成员可直接解出并校验 CRC；`-m1..m5` 压缩成员与 PPMd 成员、加密头会给出明确提示而不是静默出错。
- **LHA/LZH 全方法**：级别 0/1/2 头、`-lh0-`/`-lz4-`/`-pm0-`（store）、`-lh4-/-lh5-/-lh6-/-lh7-`（LZSS + 静态 Huffman，4/8/32/64 KB 窗口）、**`-lh1-`/`-lh2-`**（自适应 Huffman，4/8 KB 窗口）、**`-lz5-`/`-lzs-`**（LArc 两代）、**`-pm2-`**（PMarc，MSX 常用）、**`-lk7-`**（LHARK 自家 `-lh7-`，64 KB 窗口，靠 level 1 头里的 OS 字节 `' '` 认出）全部可解；扩展头（UTF 名、Unix 时间、权限）一起解析。只剩 `-lh3-`（8 KB 窗 + 静态表）与 `-pm1-` 仍按名字报不支持——两者都没有可用的样本或参考实现可以对拍。
- **ar / .deb / .a**：GNU 长名表（`//`）与 BSD `#1/len` 名前缀都支持，`.deb` 里的 `debian-binary / control.tar.* / data.tar.*` 原样列出。
- **cpio**：newc / crc / odc 三种头，目录、嵌套路径与 4 字节（newc）或零填充（odc）都按规范处理。
- **`.Z`**（Unix compress）：LZW，9→16 位码宽、块模式下的 clear 码、LSB 优先的位打包全部照 `compress` 的位流还原；`ncompress` 造的文本、二进制、300 KB 随机数据三种样本逐字节一致。
- 两层容器直接穿：`.tar.gz` / `.tar.bz2` / `.tar.xz` / `.tar.zst` 一次解出目录树，不用先解外层再解内层。
- 解这些格式只走**自研解码器**（`src/fmt/`），不依赖系统 DLL；`l` / `t` / `x` / `e` 四个命令与 7z 同语义，图形界面里也照样浏览、解压、测试。
- 仍然**不做**的：RAR5 的压缩方法（m1..m5）、MSI / CHM / WIM / VHD 等镜像类格式、RPM、XAR。界面的「7-Zip」选项页与文档都写明了"请用 7-Zip 本身打开"。

### 🔐 加密与头部
- **7zAES 双向**：`a -pPASSWORD` 建 AES-256 加密包，`x -pPASSWORD` 解官方建的加密包；C 版 SDK 缺这个 coder，加密/解密两侧都是自己挂进 coder 链的。
- **`-mhe=on` 加密头部**：文件名也一起加密，没有口令连目录都看不到。
- **`-mhc=on` 压缩头部**：头部作为独立 LZMA 流放在数据之后（`kEncodedHeader`），与官方字节级兼容。
- **口令错不装死**：走 CRC 校验失败 + 明确提示"口令可能不对"，不会静默产出垃圾文件。

### 🧰 命令行与自动化
- `a l t x e u d rn` + 全套开关：`-mx -md -mfb -mc -ms -m0/-m1/-m2 -mo -mhc -mhe -mmt -o -y -r -p -v -si -sfx -x! -i! -sdel -so -slt -bb -t7z -w @list`。
- **分卷**：`-v10m` 写出 `<包名>.001/.002/…`，读多卷直接给 `.001`，跨卷流自动拼接。
- **标准输入**：`type big.bin | 7zx a out.7z -si=big.bin`。
- **自解压**：`a -sfx out.exe …`，桩靠"起始头 CRC 校验"定位附加包，不依赖 PE 节表。
- **机器可读输出**：`-slt` 列目录、`-so` 解到 stdout、`-bb` 分级日志，退出码可脚本判定。
- 版本号一条命令注入全项目：`python3 build/version_gen.py --set 1.7.1`（构建号自动 +1）。

### 🖥️ 图形界面（7zxui.exe）
- **和 7-Zip 文件管理器同一套交互**：菜单 `文件 / 编辑 / 查看 / 书签 / 工具 / 帮助`，工具栏 `添加 / 解压 / 测试 / 复制 / 移动 / 删除 / 信息`，`归档:` 地址行 + 下拉历史 + `...` 浏览，五列列表（名称 / 大小 / 压缩后 / 修改时间 / 属性），底部状态条「就绪 | N 个对象」。
- **中文界面**：内置简体中文与英文两套字符串，`工具 → 选项 → 语言` 可切换或跟随系统；中文界面下连菜单栏与消息框都换成宋体 + GB2312 字符集（`SystemParametersInfo(SPI_SETNONCLIENTMETRICS)`），不会出现"菜单全是方块"。
- **进入子目录 / `..` 上退 / 双击文件**先解到 `%TEMP%\7zx` 再交给系统默认程序；`Ctrl+O`、`F5`、`Del`、`Ctrl+A`、`Ctrl+B` 等快捷键与 7-Zip 一致。
- **纯内建控件**：`BUTTON / EDIT / LISTBOX / STATIC`，**完全不碰 comctl32**；列表优先在运行时 `LoadLibraryA("comctl32.dll")` 拿 `SysListView32`（XP 观感），拿不到自动退回 `LISTBOX` 平铺模式，Win95 也不崩。
- **GDI 自绘状态条**（进度 + 取消），中断后已解出的文件保留。
- **多选与拖出**：多选后 `解压` 只解选中项、`删除` 删选中项；选中项上按住左键拖出，走自写 `IDataObject`(CF_HDROP) + `IDropSource` 交给资源管理器。
- **拖入即开**：任意支持的归档拖到窗口上就打开。

### 🧩 桌面集成（7zxshellext.dll）
- **右键菜单三项**：`.7z` 文件上 `Extract with 7zx here` / `Extract to "<包名>\"`，文件夹/驱动器/任意文件上 `Add to "<名字>.7z"`。
- **纯 C 手写 COM**，不链任何 C++ 运行时：`IShellExtInit` + `IContextMenu` + `IClassFactory` 三张 vtable 手摆。
- **不冻 Explorer**：`InvokeCommand` 里 `CreateProcessA` 起同目录的 `7zx.exe`，引擎不长在 DLL 里。
- **开关就一条命令**：`7zx reg` / `7zx unreg`，图形版在 `Help` 菜单里点同名项也行。

### 🕰️ 老系统兼容（本项目的重点）
- **Windows 95 OSR1 及以上**全系可跑（95 / 98 / ME / NT4 / 2000 / XP / Vista / 7 / 8 / 8.1 / 10 / 11），**XP 上体验最佳**：PE 子系统 4.00、i386 指令集基线、控制台版导入表只有 `KERNEL32.dll`。
- **无 CRT**：`-nostdlib` 只静态链 `libgcc`，入口自写，自带 memcpy/heap/argv/console。
- **Win9x 专项兜底**：`IsProcessorFeaturePresent`（2000 才有）由 `src/os/win9x_compat.c` 自实现；`-mmt` 在 95/98/ME 自动回落单线程并打印一行说明；长路径的 `\\?\` 前缀在 Win9x 上自动跳过。
- **超长路径**：NT 系上路径 ≥248 字符自动转 `\\?\C:\…` / `\\?\UNC\…`（先绝对化 + 归一化 `.`/`..`），缓冲区 1024，上限 32767。
- 逐 API 的最低系统版本与降级策略见 [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md)。

---

## 🖼️ 界面

图形版实机截图（Wine 10 + 简体中文，`工具 → 选项 → 语言` 选「简体中文」）：

![7zxui.exe 中文界面](docs/gui-zh.png)

双击目录进入下一层，`..` 回退，列宽与 7-Zip 一致（名称 / 大小 / 压缩后 / 修改时间 / 属性）：

![进入子目录](docs/gui-zh-navigate.png)

选项对话框照 7-Zip 分页：`系统 / 7-Zip / 文件夹 / 编辑器 / 设置 / 语言`，「7-Zip」页列出本版本能打开的扩展名与暂不支持的 RAR5 压缩方法 / MSI / CHM / WIM。

`帮助` 菜单里可以直接装卸资源管理器右键菜单，等价于 `7zx reg` / `7zx unreg`：

![Help menu](docs/gui-shell-menu.png)

---

## 📱 快速开始

1. 下载 [Release](https://github.com/styisme/7zx/releases) 里的 `7zx-<版本>-win32.zip`，解压得到 `7zx.exe`、`7zxui.exe`、`7zxsfs.exe`、`7zxshellext.dll`，放到**同一个目录**（右键菜单与自解压都按同目录找同伴）。
2. 双击 `7zxui.exe` 开图形版；或开命令行敲 `7zx.exe`，看到用法即安装成功。
3. 建包：`7zx a out.7z data\`；解包：`7zx x out.7z -oD:\dst`。
4. 想在资源管理器里右键就用：`7zx reg`（卸载：`7zx unreg`）。

```bat
7zx a out.7z data\                              :: 建包（默认 LZMA2 固实）
7zx a -mx=9 -md=16m out.7z data                 :: 等级 + 字典
7zx a prog.7z prog -m0=BCJ -m1=LZMA2:d=16m      :: 显式过滤链
7zx x enc.7z -pSECRET -oD:\dst                  :: 解 AES-256（含 -mhe 加密头）
7zx l out.7z -slt                               :: 列目录（机器可读）
```

完整操作手册（每个开关、界面每个按钮、版本注入、退出码）见 **[docs/USER_GUIDE_zh.md](docs/USER_GUIDE_zh.md)**。

---

## 🧰 命令行

```
7zx.exe a  <包> <文件...>        建包 / 追加（包已存在则更新）
7zx.exe u  <包> <文件...>        更新：新增 + 变更
7zx.exe d  <包> <掩码...>        删除条目
7zx.exe rn <包> <旧名> <新名>    重命名条目
7zx.exe l  <包> [-slt]           列目录
7zx.exe t  <包>                  校验 CRC
7zx.exe x  <包> [-o目录]         完整路径解包
7zx.exe e  <包> [-o目录]         摊平解包
7zx.exe x  <包> -so > dump.bin   解到 stdout
7zx.exe -version                 版本 / 构建号 / 引擎版本
7zx.exe reg | unreg              安装 / 移除资源管理器右键菜单
```

| 退出码 | 含义 |
| --- | --- |
| 0 | 成功 |
| 1 | 命令行用法错误 / 未知开关 |
| 2 | 操作失败（归档打不开、没有要压的文件、CRC 校验不过、写入失败、口令错） |

---

## 🛠️ 构建与测试

需要一台 Linux（或 WSL / MSYS2）机器与 mingw-w64 的 i686 交叉编译器：

```bash
sudo apt-get install gcc-mingw-w64-i686 binutils-mingw-w64-i686 zip
make host        # Linux 验证版 -> dist/7zx（跑测试用）
make all         # win32 + ui + shell + sfx 四件套
make release     # 打发布包 dist/7zx-<版本>-win32.zip
make test        # 回归测试（130 项；不带 `REF7Z` 时为 91 项）

REF7Z=/path/to/official/7zz make test   # 带上官方 7-Zip 做交叉验证
```

关键编译选项：`-march=i386 -mtune=i386`（386 基线，不用 CMOV/SSE）、
`-nostdlib -Wl,--entry,_zx_win_entry -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0`
（完全不链 CRT，子系统 4.00 是 Win95 认识的上限）、`-DZ7_ST`（单线程解码内核；加 `-mmt` 的源集另编一份不带 `Z7_ST` 的）。

仓库里的脚本：

| 路径 | 用途 |
| --- | --- |
| `build/version_gen.py` | 版本号注入：`--set X.Y.Z` / `--build N` / `--date` / `--print` |
| `tests/run_tests.sh` | 130 项回归（含官方交叉验证；无 `REF7Z` 时 91 项）：建包/解包/往返字节比对/官方交叉验证/分卷/加密/长路径 |
| `tests/shellext_probe.cpp` | 右键菜单 COM 探针（`CoCreateInstance` → `QueryContextMenu` → `InvokeCommand`） |
| `.github/workflows/build.yml` | CI：构建 → 跑测试 → 校验 PE 头与导入表 |

---

## 🚧 风险与局限

1. **AI 参与度高**：核心代码、文档与测试脚本均为 AI 辅助生成，人类负责真机验证与验收，请勿把本项目当作"已安全审计"的实现。
2. **加密的实现风险**：7zAES 的属性解析、SHA-256 迭代 KDF（2^19 轮）与 AES-256-CBC 是按格式规范与官方产物反推实现的，已用官方建包/官方解包双向验证；但**密码学代码未经第三方审计**。
3. **AES 解包内存峰值高**：整段密文一次性解密，峰值约为该 folder 的压缩后大小 + 解包缓冲。
4. **Win9x 只做到"按约束构造 + Wine 验证"**：PE 头、导入表、无 CRT、单线程、i386 指令集都按 95 的约束构造，并在 Wine 6.0 下跑通全部功能，但手头没有 95 真机；NT 系（XP 起）才是真机主力。
5. **多线程只在 NT 系生效**：`-mmt=N` 走 LZMA/LZMA2 线程池，Win95/98/ME 自动回落单线程（SDK 线程层用 `CreateEventW` 等 9x 只有空壳的 API）；PPMd 编码固定单线程。
6. **ANSI 代码页限制**：无 CRT、纯 ANSI，中文文件名在非中文 Windows 上会变成 `?`；这是换体积与兼容性的代价。
7. **只读格式仍在补齐**：ZIP / TAR / gz / bz2 / xz / lzma / ZSTD / ISO / CAB / RAR4 / LZH / ar 已能读写分离地打开，但 RAR5 的压缩方法、MSI、CHM、WIM、RPM、XAR 与各类磁盘镜像尚未实现；7z 之外的格式一律只读。
8. **`-mhe` + `-mhc` 组合的编码头固定 LZMA（dict 1 MB）**，不跟随 `-mx`。
9. **单文件 >4 GB 理论可行但未实测**（`GetFileSize` / `SetFilePointer` 都带高 32 位参数）。
10. **7-Zip 是 Igor Pavlov 的商标**：本项目与其无隶属关系，不提供官方支持，遇到问题请提 issue 而不是去官方论坛。

---

## 📚 相关文档

- [CHANGELOG.md](CHANGELOG.md) — 版本变更记录
- [CONTRIBUTING.md](CONTRIBUTING.md) — 开发环境、源码分层、测试要求与提交规范
- [docs/USER_GUIDE_zh.md](docs/USER_GUIDE_zh.md) — 完整操作手册
- [docs/DESIGN.md](docs/DESIGN.md) — 移植策略与分层设计（为什么不是直接编译 7-Zip）
- [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md) — Win95…11 逐 API 兼容矩阵
- [docs/COMPAT.md](docs/COMPAT.md) — 能力对照表：7zx vs 官方 7-Zip 命令行
- [docs/AI_DISCLOSURE.md](docs/AI_DISCLOSURE.md) — AI 参与范围与已知风险
- [docs/README-win.txt](docs/README-win.txt) — 随发布包分发的纯文本说明（GBK 代码页，老系统记事本可读）

---

## 📜 许可

本项目自研代码使用 [MIT 协议](LICENSE)。

第三方组件与商标说明见 [LICENSE-7Zip.md](LICENSE-7Zip.md)：`third_party/lzma-sdk/` 为 Igor Pavlov 的 **LZMA SDK 26.06 纯 C 源码（public domain）**，原样 vendor 并保留其 `License.txt`；本项目为独立实现，未使用 7-Zip 官方 C++ 应用源码，也不使用其商标。
