<p align="center"><img src="app/sce_sys/icon0.png" width="96" alt="VitaCloudSave"></p>

# VitaCloudSave

在 PS Vita 游戏的 LiveArea 点 **PS+**，把本机存档备份到自己的 WebDAV，或从云端恢复进度。也可以只装独立应用，集中管理多个游戏。

**[下载 2.1.6 公开测试版](https://github.com/tiancangji/VitaCloudSave/releases/tag/v2.1.6)** · [安装与卸载](docs/INSTALL.md) · [配置 WebDAV](docs/CONFIGURATION.md) · [恢复指南](docs/RECOVERY.md) · [故障排查](docs/TROUBLESHOOTING.md)

Manual WebDAV save backups for PS Vita, accessible from the LiveArea PS+ button or a standalone app. [English quick start](docs/EN.md)

> [!WARNING]
> **先在电脑上保留一份独立的存档备份，再测试上传和恢复。** 下载会覆盖掌机进度。安装插件前另存正在生效的 `tai/config.txt`。本机回滚和云端历史都可能轮换，不能代替独立备份。

![在 LiveArea 打开同步页，上方是坚果云快照，下方是掌机存档，中间可选择上传或下载](docs/screenshots/livearea.png)

上方是云端，下方是本机。云端显示 ZIP 的大小，本机显示存档大小，两者可以相差很大。请核对**游戏名、时间和同步方向**。

## 从哪里开始

1. 在 [Releases](https://github.com/tiancangji/VitaCloudSave/releases/tag/v2.1.6) 下载 **`VitaCloudSave-v2.1.6.zip`**，对照 `SHA256SUMS.txt` 校验。Source code 和带 `-source` 的压缩包供开发使用。
2. 用 VitaShell 安装 VPK，系统显示 `02.16`。想使用 PS+ 入口时，再按[安装指南](docs/INSTALL.md)复制配套插件并重启。独立应用可以单独使用。
3. 启动 VitaCloudSave，在游戏列表按 △，填写 HTTPS WebDAV 地址、账号和应用密码，选择「保存配置并测试云端连接」。
4. 先选一款已有存档、进度可替换的游戏。保存并完全关闭游戏，上传后等待最终提示，刷新核对云端记录。首次恢复后进游戏检查进度。

项目与索尼无关。插件借用 PS+ 按钮打开自己的页面，数据发往你配置的 WebDAV。**关闭游戏不会自动上传。** 上传后会读回完整快照核对 SHA-256，请预留约一份 ZIP 的额外下载流量。

## 想回到之前的进度

在浮层点云端或本机一行右侧的 **ⓘ**，或在独立应用的游戏详情按 △。在列表中选中目标时间，再核对恢复提示。

| 云端历史快照 | 本机回滚备份 |
| --- | --- |
| ![云端的五个历史时间点](docs/screenshots/history.png) | ![本机的三个恢复前备份](docs/screenshots/rollback.png) |
| 默认保留 5 份，时间不明等情况下可能更多。 | 正常恢复后保留最近 3 份自动备份。 |

切换设备后重新打开页面或按 □ 刷新，避免使用过期列表。请勿从两台设备同时上传同一游戏。遇到上传结果不明、断网或恢复中断，先保留原件，按[恢复指南](docs/RECOVERY.md)处理。

## 实测环境与限制

| 项目 | 2.1.6 实测范围 |
| --- | --- |
| 掌机 | PS Vita 1000 型（PCH-1000 系列），3.65 Enso，taiHEN，使用 VitaShell 安装 |
| 云端 | 坚果云 HTTPS WebDAV，`dav.jianguoyun.com` |
| 示例游戏 | 《真 流行り神》 `PCSG00380` |
| 实机记录 | 独立应用游戏列表、PS+ 同步页、上传、云端历史、本机备份列表、下载及恢复。详见[测试记录](docs/TESTING.md)。 |

- PS Vita 2000 型（PCH-2000 系列）和 PS TV 尚未进行真机验证。
- 面向原生 PS Vita 游戏，扫描 `ux0:user/00/savedata/`。先在目标机上进入游戏创建存档并退出。其他固件、跨账号、跨区和不同游戏版本之间的恢复未经确认。
- 服务需要支持 HTTPS WebDAV、PROPFIND、MKCOL、MOVE 等操作。浮层要求 Basic 认证。[服务要求](docs/WEBDAV.md)
- 单份 ZIP 和解压后总量分别限制为 128 MiB。下载、回滚备份和恢复需要额外空间。写入期间请勿关机。
- `config.ini` 保存明文应用密码，云端及本机备份 ZIP 含解密存档。建议使用专用应用密码和私有目录。不要上传配置文件、完整日志或存档到 Issues。

## 开发、反馈与授权

[Windows 构建](docs/BUILD.md) · [工程结构](docs/ARCHITECTURE.md) · [更新记录](CHANGELOG.md) · [第三方组件与声明](THIRD_PARTY_NOTICES.md)

公开依赖已在隔离环境中编译并通过离线测试。发布包使用实测文件，与公开依赖重编的独立应用和 UI 哈希有差异。[版本说明](docs/RELEASE.md)

遇到问题请在 [Issues](https://github.com/tiancangji/VitaCloudSave/issues) 提供版本、固件、入口、操作步骤和已脱敏的错误码。

© 2026 [tiancangji](https://github.com/tiancangji) · 原创代码和文档采用 [MIT](LICENSE)。第三方组件、游戏画面和系统界面归各自权利人所有。浮层使用 [ScePaf-RE](https://github.com/GrapheneCt/ScePaf-RE) 的接口资料构建，所用提交未见明确许可，相关生成物的分发授权尚未确认。详见[第三方声明](THIRD_PARTY_NOTICES.md)。
