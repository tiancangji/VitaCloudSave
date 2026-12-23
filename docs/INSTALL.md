# 安装、升级与回退

适用环境为 PS Vita 3.65 Enso、taiHEN、VitaShell。先保存并完全关闭游戏，结束所有同步。把重要存档、现有插件和正在生效的 `tai/config.txt` 另存到电脑。升级时也保留旧版安装包。

## 动手前先做备份

1. 通过自己熟悉且验证过的备份工具，把重要游戏的当前进度另存到电脑。保留原目录和版本信息，确认备份可读。没有独立备份时，先用可放弃进度的游戏试跑。
2. 复制当前生效的 `tai/config.txt` 和待替换的旧插件到电脑。已有本机回滚记录的用户请一并备份 `ux0:data/VitaCloudSave/local_backup/`。
3. 确认电量充足、存储卡空间够用。不要在游戏仍运行、同步未完成或已有恢复中断提示时继续覆盖。

## 核对下载

将安装 ZIP 与 SHA256SUMS.txt 放在同一目录。在 PowerShell 执行 `Get-FileHash .\VitaCloudSave-v2.1.6.zip -Algorithm SHA256`，与清单中相同文件名的哈希对照。不同则停止安装。解压后的 SHA256.txt 另列包内各文件的哈希。

## 只使用独立应用

把 `VitaCloudSave.vpk` 复制到 `ux0:VPK/`，在 VitaShell 中选中安装。包内含 PFS 用户及内核模块，安装会请求扩展权限。请先核对来源和 SHA-256。安装后确认版本为 `02.16`。只用独立应用可跳过以下插件步骤，直接[配置账号](CONFIGURATION.md)。

![独立应用中的游戏与本机存档列表，底部显示按三角键进行云端设置](screenshots/games.png)

图中是一个设备的目录扫描结果。列表中出现的应用没有全部做过存档恢复测试。请选择已经创建过本机存档的原生 PSV 游戏。

## 启用 LiveArea 的 PS+ 入口

先安装独立应用。解压发行包后，目录名 `ux0` 和 `ur0` 分别对应掌机的两个分区。请复制表中的文件，不要替换整个目录。缺少子目录时可以新建。

| 压缩包内文件 | VitaShell 目标位置 |
| --- | --- |
| `ux0/VPK/VitaCloudSave.vpk` | `ux0:VPK/VitaCloudSave.vpk` |
| `ux0/data/VitaCloudSave/vitacloud_ui_216.suprx` | `ux0:data/VitaCloudSave/vitacloud_ui_216.suprx` |
| `ur0/tai/vitacloud_shell.suprx` | `ur0:tai/vitacloud_shell.suprx` |

1. 找到当前生效的 `ur0:tai/config.txt` 或 `ux0:tai/config.txt`。仅编辑生效的那份。保留原有插件和分段。
2. 找到 `*main`，在该段下一行加入下面的插件路径。已有同一条目就跳过。没有该段时在末尾加入两行。

```text
*main
ur0:tai/vitacloud_shell.suprx
```

3. 只需注册 Shell 插件。不要把 UI 或 PFS 模块写入 tai 配置。退出 FTP，完全关机再开机。
4. 打开独立应用，在游戏列表按 △ 配置并测试连接。回到一款有存档的游戏 LiveArea，点 PS+，确认标题正确。未出现同步页时参看[故障排查](TROUBLESHOOTING.md)。

## 升级、回退与卸载

- **升级**　保存旧版三个文件，将新版三个文件按表放好、安装新版 VPK，再完整重启。旧 Shell 可能仍在内存中，重启前保留旧版 UI。不要混用不同版本插件。
- **回退**　先停用插件，确认没有未完成的恢复或上传。用备份的同一版本 VPK、Shell 及其原名 UI 恢复，安装后重新启用插件并重启。若系统拒绝降级，先保留数据，不要直接删除应用。
- **停用插件**　在生效配置中仅给本项目 Shell 路径行加 `#`，保存后完整重启。保留 `*main` 以及其他插件。
- **卸载**　先停用插件并备份 `ux0:data/VitaCloudSave/`。确认重启后浮层已停用，再移走本项目插件并卸载独立应用。保留本机回滚 ZIP 和云端快照，不要删除游戏的 savedata。配置备份请私下保管。

## 可选的电脑部署

仅适用于已有源码及对应 `dist/` 的开发者。启动 VitaShell FTP，在可信局域网内用掌机实际地址替换示例。下列命令默认不写入账号或 tai 配置。

```powershell
python -X utf8 -B tools/deploy_psv.py --ip 192.168.1.20 --port 1337 --no-config-txt
```

脚本将 `dist/vitacloud_ui.suprx` 改为对应版本的文件名，先备份到 `backups/ftp_backup/`，再暂存、回读、改名和复核。首次安装可用 `--enable-plugin` 代替 `--no-config-txt`，自动查找配置时优先 ux0，再查 ur0。安装 VPK 和完全重启仍须手动完成。

若自行保留了 `backups/2.1.5/` 内的三个原始 dist 文件和 `sha256.json`，可用 `--restore-215` 回退，其他版本参数见 `--help`。公开源码和安装包不附带个人备份。
