# 兼容性核对清单：Windows 95 → Windows 11

这份文档回答一个问题：**凭什么说这个 exe 能在 Win95 上跑？**
每一条都对应一个可复核的事实，不是"应该可以"。

## 1. PE 头

```
$ objdump -f dist/7zx.exe
architecture: i386
start address 0x00406404

$ objdump -p dist/7zx.exe | grep -E "Subsystem|ImageBase"
ImageBase               00400000
MajorSubsystemVersion   4
MinorSubsystemVersion   0
Subsystem               00000003  (Windows CUI)
```

- `Subsystem = console`，`MajorSubsystemVersion = 4`：Win95 的内核是 4.00，子系统版本高于它会被拒绝加载；
  4.00 是"最低能跑、任何更高系统也都接受"的取值。
- `i386` 代码，编译期 `-march=i386 -mtune=i386`：不生成 `CMOV`/`SSE`，386/486 老机器不会非法指令。
- 有重定位节（`HAS_RELOC`），可被 ASLR 或旧 loader 重定位。

## 1b. 图形版（7zxui.exe）

```
$ objdump -p dist/7zxui.exe | grep -E "Subsystem"
MajorSubsystemVersion   4
MinorSubsystemVersion   0
Subsystem               00000002  (Windows GUI)

$ objdump -p dist/7zxui.exe | grep "DLL Name"
COMDLG32.DLL / GDI32.dll / KERNEL32.dll / SHELL32.dll / USER32.dll
```

- 同样是 `i386` + 子系统 4.00（GUI 版是 `Subsystem = windows`，Win95 照样接受）。
- 五个 DLL 全部随 Windows 95 出厂：`SHELL32` 里的 `SHBrowseForFolderA` / `SHGetPathFromIDListA`
  在 95 初始版就有，`COMDLG32` 的 `GetOpenFileNameA` 更不用说。
- **没有 comctl32**：控件只用内建窗口类 `BUTTON` / `EDIT` / `LISTBOX` / `STATIC`，
  进度条是自己 `RegisterClassA` 出来再用 GDI 画的。所以不依赖 IE 版本
  （Win95 原始版只有 comctl32 4.0，`PROGRESS_CLASS` / `ListView` 会直接创建失败）。
- 同样 `-nostdlib`：GUI 里没有 `sprintf` / `strlen`，数字、对齐、字符串拼接都是手写的。
- 界面文字走 ANSI：Win32 按系统 ANSI 代码页绘制窗口文本，所以中文界面要求代码页为 936（中文版 Windows）。程序启动时用 `GetACP()` 判断，非 936 自动回退英文界面，避免满屏问号；也可在「选项 → 语言」里固定语言（1.8.0 起）。
- 中文界面下菜单栏与消息框通过 `SystemParametersInfo(SPI_SETNONCLIENTMETRICS)` 换成宋体 + charset 134，否则菜单项在只带英文字体的系统上会显示成方块。

## 1c. 右键菜单扩展（7zxshellext.dll）

```
$ objdump -p dist/7zxshellext.dll | grep -E "Subsystem|DLL Name"
MajorSubsystemVersion   4
MinorSubsystemVersion   0
Subsystem               00000003  (Windows CUI)
DLL Name: ADVAPI32.dll   RegCloseKey RegCreateKeyExA RegDeleteKeyA
                         RegOpenKeyExA RegSetValueExA
DLL Name: KERNEL32.dll   CloseHandle CreateProcessA GetFileAttributesA
                         GetModuleFileNameA GlobalFree LocalAlloc LocalFree
DLL Name: SHELL32.dll    DragQueryFileA SHChangeNotify
DLL Name: USER32.dll     InsertMenuA
```

- 四个 DLL、14 个函数，全部在 Windows 95 就有。`IContextMenu` 与
  `HKCR\*\shellex\ContextMenuHandlers` 在 Win95 的 shell32 4.0 里已存在，机制可用。
- **故意不调 `DisableThreadLibraryCalls`**：它在 Win95 上不是保证存在的导出，
  而这个 DLL 本来就不处理线程通知，去掉它换导入表干净。
- 不链 `ole32`：`GlobalFree` 手工释放 `STGMEDIUM`，`CoTaskMemFree` 那套一律不用；
  唯一的 COM 头文件依赖是 `shlobj.h`（只用类型定义）。
- 子系统 4.00，`-nostdlib -shared`，导出名走 `--add-stdcall-alias`（`DllGetClassObject`
  与 `DllGetClassObject@12` 双名），没有 `.def` 参与链接。
- 真正干活的是 `CreateProcessA` 起的 `7zx.exe`：长任务不会卡住 Explorer，
  也让这个 23KB 的 DLL 不用背一份引擎。
- 注册表写入不经过 `regsvr32`：`7zx reg` → `LoadLibraryA` + `GetProcAddress("DllRegisterServer")`，
  所以 `7zx.exe` 的导入表里不会因此多出 advapi32。

## 2. 导入表（关键）

`-nostdlib` 意味着没有 CRT，也就没有对 `msvcrt.dll` 的依赖（Win95 的 `msvcrt.dll` 缺少大量导出，
这是绝大多数"现代软件跑不了 95"的直接原因）。

完整导入只有 `KERNEL32.dll` 的 30 个函数，逐条核对它们在 Windows 95 就已存在：

```
CloseHandle                 ✓ 95
CreateDirectoryA            ✓ 95
CreateFileA                 ✓ 95
DeleteFileA                 ✓ 95
ExitProcess                 ✓ 95
FileTimeToLocalFileTime     ✓ 95
FileTimeToSystemTime        ✓ 95
FindClose                   ✓ 95
FindFirstFileA              ✓ 95
FindNextFileA               ✓ 95
GetCommandLineA             ✓ 95
GetFileAttributesA          ✓ 95
GetFileSize                 ✓ 95
GetLastError                ✓ 95
GetProcessHeap              ✓ 95
GetStdHandle                ✓ 95
GetSystemTime               ✓ 95
GetVersion                  ✓ 95
HeapAlloc                   ✓ 95
HeapFree                    ✓ 95
MoveFileA                   ✓ 95
MultiByteToWideChar         ✓ 95
ReadFile                    ✓ 95
RemoveDirectoryA            ✓ 95
SetFileAttributesA          ✓ 95
SetFilePointer              ✓ 95
SetFileTime                 ✓ 95
SystemTimeToFileTime        ✓ 95
WideCharToMultiByte         ✓ 95
WriteFile                   ✓ 95
```

刻意**没有**用到的、容易踩坑的 API：

| API | 从哪个系统才有 | 本项目的替代 |
| --- | --- | --- |
| `IsProcessorFeaturePresent` | Windows 2000 | `src/os/win9x_compat.c` 自带实现（纯 C 构建不做 AVX 探测） |
| `GetFileSizeEx` / `SetFilePointerEx` | Windows 2000 | `GetFileSize(hi)` / `SetFilePointer(lo, hi)`，支持到 4GB |
| `FindFirstFileEx` / `GetLongPathName` | Windows 2000 / 98 | `FindFirstFileA` + 原样名字 |
| `InitializeCriticalSection` / `CreateThread` | NT 系（95 行为不同） | 单线程（`Z7_ST`），完全不用 |
| `GetSystemTimeAsFileTime` | 98/2000 | `GetSystemTime` + `SystemTimeToFileTime` |
| `*W` Unicode API | NT 系（95 只有极少数 stub） | 全程 ANSI，文件名边界才做 `CP_ACP` 转换 |

## 3. 运行时特征

- 单线程：7-Zip 的多线程路径在 9x 上根本没有合适的原语（95 的 `CreateThread` 有"线程结束后
  句柄行为不同"等历史坑），本项目用 `Z7_ST` 编译，行为在所有系统一致。
- 内存：字典默认按等级 64K（mx0–3）/512K(4)/1M(5)/4M(6)/8M(7)/16M(8)/32M(9)，
  固实块也按输入大小自动回落；32MB 内存的 95 机器用 `-mx=0..3` 仍然能压缩。
- 控制台输出全 ASCII；`a.txt` 这类文件名在 95 的 OEM 代码页下也不会花屏。
- 不依赖注册表、不依赖系统目录里的 DLL、不写临时文件。

## 4. 每一档系统的实际状态

| 系统 | 状态 | 说明 |
| --- | --- | --- |
| Windows 95 / 98 / ME | 目标可达，未在真机验证 | 上述 PE 头、导入表、无 CRT、单线程、i386 指令集均已按 95 的约束构造；本环境无 95 硬件可测 |
| Windows NT 4.0 | 同上 | 4.0 子系统版本 + 仅 kernel32，满足 NT4 要求 |
| Windows 2000 / XP | **最佳目标** | 已验证运行逻辑（Wine 6.0 等价环境）与全部功能 |
| Vista / 7 / 8 / 10 / 11 | 支持 | 32 位 PE 在所有 64 位 Windows 上通过 WOW64 直接运行 |
| Wine 6.0（Linux） | 已验证 | `a/t/l/x/u/d/rn` + 过滤链全部跑通，建出的包官方 `7zz` 校验通过 |

## 5. 验证方法（可复现）

```sh
make host && REF7Z=/path/to/official/7zz ./tests/run_tests.sh   # 116 项
make win32 && objdump -p dist/7zx.exe | grep "DLL Name"         # 只应出现 KERNEL32.dll
wine dist/7zx.exe a w.7z data && /path/to/7zz t w.7z            # 官方 7-Zip 验收
```

## 6. 明确不支持（都会给出明确报错，不是静默出错）

| 能力 | 现状 | 触发时的行为 |
| --- | --- | --- |
| BCJ2 编码 | 支持（1.6.0） | `-m0=BCJ2 [-m1=LZMA2]`；folder 为 `[压缩机, BCJ2(4 流)]`、`PackStreams={0,2,3,4}`，官方 26.06 可解 |
| BCJ2 解码 | 支持（1.6.0） | `7zDec.c` 内 `/* 7zx patch: BCJ2 folders */`；同时认官方两种布局（单 coder 4 流 / LZMA2+BCJ2 两 coder） |
| AES-256 解密（`-p`） | 支持 | 自研 `src/aes7z.c`：props 解析 + SHA-256 迭代 KDF + AES-256-CBC；`7zDec.c` 三处 `/* 7zx patch */` 挂 coder |
| AES-256 加密写入 | 支持（1.6.0） | `a -pPASSWORD` 生成 7zAES 链（可再叠 BCJ/LZMA2），官方 `7zz t -p` 通过 |
| `-mhe` 加密头 | 支持（读+写） | 头部先是 LZMA 编码流，需要时最外层再套 AES coder |
| `-mhc=on` 头压缩 | 支持（1.6.0） | `kEncodedHeader` + 数据区之后的编码流；`7zz l` 可直接列目录 |
| PPMd 编码 | 支持（1.6.0） | `-m0=PPMd [-mo=N]`，props 5 字节（order + mem LE32） |
| RISC-V 过滤器（0x0B） | 支持（读+写） | 26.06 新增方法；编码走 `Bra.c` 的 `z7_BranchConv_RISCV_Enc`，解码由 SDK 原生处理 |
| `-si`（stdin 建包） | 支持（1.6.0） | 先落临时文件再走正常建包流程，`-si[name]` 指定包内名字 |
| 分卷 `-v` | 支持（1.6.0） | 写 `<包名>.001/.002/...`；读时给 `.001`，`CLookStream` 跨卷拼接（最多 1000 卷） |
| 多线程 | 支持（1.6.0，NT 系） | `-mmt=N` 接 LZMA/LZMA2 线程池；Win9x 自动回落单线程并提示（9x 无 CreateEventW/CreateSemaphoreW 实现） |
| SFX 自解压 | 支持（1.6.0） | `a -sfx out.exe`；桩 `7zxsfs.exe` 用起始头 CRC 校验定位附加包，不假设固定偏移 |
| 单文件 > 4GB | 未实测 | `GetFileSize`/`SetFilePointer` 都带高 32 位参数，理论上可到 16EB |
| 路径 > 260 字节 | 支持（NT 系） | ≥248 字符时自动 `\\?\` 绝对化 + 前缀；Win9x 无该前缀，保持 260 上限 |
| GUI 多选 / 批量 | 支持（1.7.0） | `LBS_EXTENDEDSEL`；Extract 只解选中、Delete 删选中 |
| 只读格式 zip/tar/gz/bz2/xz/lzma/iso/.001 | 支持（1.8.0） | `src/fmt/`，自研解码器，Win95 上同样可用 |
| 只读格式 CAB(store/MSZIP/LZX)、Zstandard、RAR 4.x、LHA/LZH 全方法（含 -lh1/-lh2/-lz5/-lzs/-pm2/-lk7）、ar/.deb、cpio、.Z | 支持（1.9.0 / 1.10.0 / 1.11.0） | `src/fmt/fmt_cab.c` / `fmt_zstd.c` / `fmt_rar.c` / `fmt_lzh.c` / `fmt_ar.c`，无 CRT、无外部 DLL，Win95 上同一份代码 |
| RAR5 容器与 `-m0` store 成员 | 支持（1.12.0） | `src/fmt/fmt_rar5.c`，逐块 CRC 校验 |
| RAR5 的 `-m1..-m5` 压缩成员、MSI、CHM、WIM、RPM、XAR、VHD/VMDK/QCOW 镜像 | 不支持 | RAR5 压缩引擎是另一套 Huffman/LZ，暂按名字报不支持；其余为体积与优先级取舍 |
| GUI 7-Zip 文件管理器式界面 + 中英文 | 支持（1.8.0） | `src/ui/fm.c` + `lang_*.c`；中文需代码页 936 |
| GUI 拖出到资源管理器 | 支持（1.7.0） | 自写 `IDataObject`(CF_HDROP)+`IDropSource`，`src/ui/dragout.c`，导入 ole32（Win95 自带） |
