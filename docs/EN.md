# VitaCloudSave 2.1.6

Back up native PS Vita saves to your own HTTPS WebDAV storage. Use the standalone app or install the optional LiveArea integration to access the current game's saves through the PS+ button. This is unofficial homebrew. It does not use Sony cloud storage or sync automatically.

**Public beta tested on a PS Vita 1000-series (PCH-1000 series) running 3.65 Enso with taiHEN, VitaShell and Jianguoyun WebDAV.** See the [test record](TESTING.md) for the upload and restore flow. PS Vita 2000-series (PCH-2000 series) and PS TV have not been tested on real hardware. Other firmware, providers, game revisions and cross-account restores are unverified.

**Back up saves to a computer before installing or restoring.** Keep an independent copy of the active tai config. Automatic rollback backups rotate. Do not rely on them as your only backup.

## Install

1. Keep a separate backup of your saves and active tai config. Close the game and stop any sync. Use the player ZIP from Releases, not the auto-generated source archive.
2. Install `ux0:VPK/VitaCloudSave.vpk` with VitaShell. The package includes a kernel helper and requests extended permissions. Verify the source and checksum first.
3. For optional LiveArea support, copy `ux0:data/VitaCloudSave/vitacloud_ui_216.suprx` and `ur0:tai/vitacloud_shell.suprx` to the matching partitions. Add only `ur0:tai/vitacloud_shell.suprx` once under `*main` in the active tai config. Fully power off and restart.
4. In the standalone app, press Triangle on the game list. Enter your WebDAV endpoint, username and app password. Select the last option to save and test. The overlay uses Basic authentication over HTTPS.
5. Start with a disposable save. Save and close the game before uploading. Check the destination and version before restoring. Restoring overwrites local progress. Do not interrupt writes. To see history and local backups, press Triangle on the game detail screen.

The interface is in Chinese. 上传 means upload, 下载 means download, 取消 means cancel. The app reads back each upload to verify SHA-256. ZIP size and total extracted size are each limited to 128 MiB. The device needs an existing save container.

## Privacy and removal

App credentials are stored in plaintext. Backup ZIPs contain decrypted saves. Never share configuration, personal saves or unredacted logs. To disable the overlay, comment out its Shell line and fully reboot before moving the plugins. Keep `ux0:data/VitaCloudSave/local_backup/` and your remote backups.

[Chinese manual](INSTALL.md) · [Recovery](RECOVERY.md) · [Build](BUILD.md) · [MIT](../LICENSE) · [Third-party notices](../THIRD_PARTY_NOTICES.md)

The MIT license applies to original work only. The overlay uses interface definitions from ScePaf-RE. No explicit license was found in the pinned revision. Redistribution rights for derived build artifacts remain unconfirmed. See [third-party notices](../THIRD_PARTY_NOTICES.md).
