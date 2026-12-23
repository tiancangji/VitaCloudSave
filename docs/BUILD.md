# 从公开源码构建

目标环境为 Windows x64、Python 3.13、Git、VitaSDK。仅安装软件请看[安装指南](INSTALL.md)，无需编译。源码构建不需要私人的存档、凭据或工程备份。

## 1. 准备工具链

使用 [VitaSDK](https://vitasdk.org/) 的 Windows 工具链，安装 taiHEN 开发包。验证环境为 [SDK 快照 20260825.611.1](https://github.com/vitasdk/autobuilds/releases/tag/sdk-snapshot-20260825.611.1) 中的 vitasdk-core 2026.08.1、GCC 15.2.0 和 taiHEN 0.11。确认 `bin` 里有 `arm-vita-eabi-gcc.exe`、`arm-vita-eabi-run.exe`、`vita-libs-gen-2.exe`，SDK 的 `arm-vita-eabi/lib` 中有 `libtaihen_stub.a`。

在新解压的**短路径**目录打开 PowerShell。以下命令中的 SDK 路径按实际位置填写。使用独立 Python 虚拟环境，避免覆盖已有安装。

```powershell
$env:VITASDK = 'D:\VitaSDK'
$env:PYTHONUTF8 = '1'
python -m venv .venv
.\.venv\Scripts\python.exe -X utf8 -m pip install -r requirements-build.txt
.\.venv\Scripts\python.exe -X utf8 -B tools/fetch_dependencies.py
.\.venv\Scripts\python.exe -X utf8 -B build_all.py
.\.venv\Scripts\python.exe -X utf8 -B tests/run.py
```

可用 `CMAKE`、`NINJA` 环境变量指定各自的可执行文件。默认从虚拟环境和 PATH 查找。

## 2. 依赖从哪里来

- [公开输入清单](public-dependencies.json)锁定 [VitaSDK 库包](https://github.com/vitasdk/vitasdk-autobuild/releases/tag/packages-2026.08-snapshot-20260813.3.1)、两个 PAF 项目的提交和 [curl CA 证书包](https://curl.se/docs/caextract.html)。先核对全部 15 个下载的 SHA-256，再展开所需头文件、静态库与证书，构建 PAF 弱导入库。
- 默认缓存为 `build/downloads/`。离线构建可在新目录运行 `python -X utf8 -B tools/fetch_dependencies.py --offline --cache D:\VitaCache`，缓存文件名为清单的键。首次汇编约 4,000 个导入桩，可能需要数分钟。
- 下载校验失败时检查来源和缓存，不要直接更新哈希。准备过程保护已有 `third_party/` 和 PAF 编译目录。如果准备阶段被打断，请换新源码目录并复用已下载的缓存。
- 导入库组装后，脚本会对 5 个 PAF 头文件应用本项目所需的兼容声明。依赖准备完成后可反复执行 `python -X utf8 -B tools/dependencies.py`。公开构建使用 [public-files.json](public-files.json)，以 `third_party/.public-build` 为标记。旧版开发环境采用 [dependencies.json](dependencies.json)，其 619 项记录仅用于维护旧构建。不要将两套依赖混装。

## 3. 产物与验证

构建脚本生成 LiveArea 图标，编译 PFS 辅助模块、VPK、Shell 和 UI，核对 VPK 内部文件、版本与 UI 文件名。`dist/` 内有 VPK、两个插件和 `sha256.json`。部署工具会给 UI 插件加上版本后缀。切换 SDK、工作目录或依赖来源时请用全新构建目录。

对线程库进行调试或重新链接时，使用与 SDK 匹配的 [pthread-embedded 源码](https://github.com/vitasdk/pthread-embedded/tree/11d2e5722d98c86f33c908fc47b2cf6e55205db5)。在单独的 SDK 副本中替换相应头文件及 `arm-vita-eabi/lib/libpthread.a`，用 `VITASDK` 选择该副本后从干净目录重新构建。第三方说明见[组件清单](../THIRD_PARTY_NOTICES.md)。

## 4. 本地打包

完成构建和测试后，在工程根目录运行以下命令。线程库归档取自[固定提交](https://codeload.github.com/vitasdk/pthread-embedded/zip/11d2e5722d98c86f33c908fc47b2cf6e55205db5)，保持下载内容原样。

```powershell
python -X utf8 -B tools/prepare_release.py --pthread-source D:\VitaCache\pthread-embedded.zip
```

输出在 `release/v2.1.6/`，含独立的公开目录、源码 ZIP、玩家 ZIP、发布说明和 SHA-256。工具只写入新的本地目录，不创建远程仓库，不执行 Git 推送。再次打包可用 `--out` 指定一个尚不存在的目录。公开源码以 `docs/source-files.txt` 为准。新增源码或文档时同步更新清单。仅公开 `github/` 中的源码树。不要将整个工作区、发布工具的缓存或旧仓库历史上传。
