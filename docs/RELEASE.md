# VitaCloudSave 2.1.6 · 公开测试版

在 PS Vita 的游戏 LiveArea 点 **PS+**，手动上传、下载和恢复自己的 WebDAV 存档。也可单独安装 VPK。项目与索尼无关，不使用官方云存档服务。

> **先备份，再安装。** 请把重要游戏进度和生效的 `tai/config.txt` 另存到电脑，确认备份可读。下载会覆盖本机存档。云端历史和本机回滚副本都会轮换。首次试用请选进度可替换的游戏。

![VitaCloudSave 实机同步页面](https://raw.githubusercontent.com/tiancangji/VitaCloudSave/v2.1.6/docs/screenshots/livearea.png)

## 下载和安装

- **玩家请下载 [VitaCloudSave-v2.1.6.zip](https://github.com/tiancangji/VitaCloudSave/releases/download/v2.1.6/VitaCloudSave-v2.1.6.zip)**，对照 `SHA256SUMS.txt` 校验。带 `-source` 的 ZIP 和 GitHub 的 Source code 供开发使用。
- 解压后先读 `安装说明.txt`。VPK 版本显示 `02.16`，含 PFS 内核辅助模块，需要扩展权限。使用 PS+ 入口时请安装同包的两个插件，只把 Shell 路径加入 `*main`，再完全重启。
- [图文安装](https://github.com/tiancangji/VitaCloudSave/blob/v2.1.6/docs/INSTALL.md) · [WebDAV 配置](https://github.com/tiancangji/VitaCloudSave/blob/v2.1.6/docs/CONFIGURATION.md) · [恢复与中断处理](https://github.com/tiancangji/VitaCloudSave/blob/v2.1.6/docs/RECOVERY.md)

## 这版做了什么

支持从 LiveArea 或独立应用访问存档。上传后读回整份快照核对 SHA-256。恢复前预检 ZIP，已有可备份的进度会先留在掌机上。相比 2.1.5，独立应用增加了恢复前的游戏状态检查，两个入口都支持 JSON Unicode 转义。

## 测试环境与已知限制

已在一台 PS Vita 3.65 Enso、taiHEN、VitaShell、坚果云 HTTPS WebDAV 环境下完成真机验证。示例游戏为《真 流行り神》（PCSG00380）。[查看测试过程与实机截图](https://github.com/tiancangji/VitaCloudSave/blob/v2.1.6/docs/TESTING.md)。其他固件、云服务及跨账号恢复尚未验证。

1. 请先在目标机上创建游戏存档。操作前保存并关闭游戏，不会自动上传。换设备后重新打开页面或刷新，避免使用旧快照。
2. 进度按阶段显示。看到上传 100% 仍须等到最终提示。恢复写入期间不要关机。单份 ZIP 和解压总量各不超过 128 MiB。
3. 掌机配置含明文应用密码，ZIP 含解密存档。反馈时请遮盖账号、服务地址及个人信息，勿公开完整日志或存档。

## 构建和第三方说明

安装包沿用真机验证的文件。用公开依赖重编已通过 5 组离线测试，Shell 哈希一致，UI 和 VPK 主程序哈希有差异。请使用本次发行清单核对下载。

原创代码采用 MIT。浮层使用 GrapheneCt 的 ScePaf-RE 接口资料，固定提交未见明确许可，相关生成物的分发授权尚未确认。详见[第三方组件与声明](https://github.com/tiancangji/VitaCloudSave/blob/v2.1.6/THIRD_PARTY_NOTICES.md)。

**English** · Chinese-language PS Vita homebrew for manual WebDAV backups. Back up your saves and tai config first. [English quick start](https://github.com/tiancangji/VitaCloudSave/blob/v2.1.6/docs/EN.md).
