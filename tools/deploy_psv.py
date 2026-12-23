#!/usr/bin/env python3
r"""
Deploy VitaCloudSave.vpk, the Shell and UI plugins, and optional configuration to PS Vita over VitaShell FTP.

Usage:
  python -X utf8 tools/deploy_psv.py --ip 192.168.1.20 --port 1337
"""
import argparse
import datetime
import hashlib
import ftplib
import io
import json
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIST = ROOT / "dist"


def ftp_mkdir_p(ftp: ftplib.FTP, remote_dir: str) -> None:
    parts = [p for p in remote_dir.strip("/").split("/") if p]
    cur = ""
    for p in parts:
        cur += "/" + p
        try:
            ftp.mkd(cur)
        except ftplib.error_perm:
            pass


def ftp_bytes(ftp: ftplib.FTP, remote: str) -> bytes:
    buf = io.BytesIO()
    ftp.retrbinary(f"RETR {remote}", buf.write, blocksize=32768)
    return buf.getvalue()


def existing(ftp, remote):
    parent, name = remote.rsplit("/", 1)
    rows = []
    ftp.retrlines("LIST " + parent + "/", rows.append)
    if any(not row.startswith(("-", "d", "l")) or len(row.split()) < 9 for row in rows):
        raise RuntimeError("目录列表格式异常，停止部署 " + parent)
    if not any(row.split(None, 8)[-1].casefold() == name.casefold() for row in rows):
        return None
    return ftp_bytes(ftp, remote)


def remove_stage(ftp, path):
    try:
        ftp.voidcmd("DELE " + path)
    except ftplib.all_errors:
        print("未确认临时文件清理结果", path, flush=True)


def deploy_verified(ftp, targets, reconnect=None):
    """targets maps remote names to bytes. Never modify an unverified original."""
    tag = datetime.datetime.now().strftime("%Y%m%d_%H%M%S_%f")
    backup = ROOT / "backups" / "ftp_backup" / tag
    backup.mkdir(parents=True)
    print("本机备份", backup, flush=True)
    records, attempted, partial = [], [], []
    manifest = {}
    owned = None
    try:
        for remote, data in targets.items():
            old = existing(ftp, remote)
            if old == data:
                print("已回读确认相同", remote, hashlib.sha256(data).hexdigest(), flush=True)
                continue
            name = remote.rsplit("/", 1)[1]
            if old is not None:
                (backup / name).write_bytes(old)
                if (backup / name).read_bytes() != old:
                    raise RuntimeError("本机备份校验失败 " + remote)
            temp, prev = remote + "." + tag + ".part", remote + "." + tag + ".bak"
            manifest[remote] = dict(previous=prev, staged=temp,
                                    old=hashlib.sha256(old).hexdigest() if old is not None else None,
                                    new=hashlib.sha256(data).hexdigest())
            (backup / "transaction.json").write_text(json.dumps(manifest, indent=2), encoding="utf8")
            partial.append(temp)
            print("暂存", remote, len(data), flush=True)
            ftp.storbinary("STOR " + temp, io.BytesIO(data), blocksize=32768)
            if ftp_bytes(ftp, temp) != data:
                raise RuntimeError("暂存文件校验失败 " + remote)
            records.append((remote, temp, prev, old, data))
        for record in records:
            remote, temp, prev, old, data = record
            if existing(ftp, remote) != old:
                raise RuntimeError("部署期间文件发生变化 " + remote)
            attempted.append(record)
            if old is not None:
                ftp.rename(remote, prev)
            ftp.rename(temp, remote)
            partial.remove(temp)
            if ftp_bytes(ftp, remote) != data:
                raise RuntimeError("部署后校验失败 " + remote)
            print("已回读验证", remote, "SHA256", hashlib.sha256(data).hexdigest(), flush=True)
    except BaseException:
        if reconnect:
            try:
                owned = reconnect()
                ftp = owned
            except ftplib.all_errors:
                print("重连失败，保留本机备份和事务记录", backup)
        for remote, temp, prev, old, data in reversed(attempted):
            try:
                current = existing(ftp, remote)
                if current == old:
                    continue
                if old is not None and existing(ftp, prev) != old:
                    raise RuntimeError("旧文件备份不匹配")
                if current is not None:
                    if current != data:
                        raise RuntimeError("正式文件内容异常，保留现场")
                    ftp.rename(remote, remote + "." + tag + ".failed")
                if old is not None:
                    ftp.rename(prev, remote)
                if existing(ftp, remote) != old:
                    raise RuntimeError("回滚校验失败")
            except Exception as exc:
                print("自动回滚未确认", remote, prev, backup, exc, flush=True)
        raise
    else:
        for _, _, prev, old, _ in records:
            if old is not None:
                remove_stage(ftp, prev)
    finally:
        for temp in partial:
            try:
                if existing(ftp, temp) is not None:
                    remove_stage(ftp, temp)
            except ftplib.all_errors + (RuntimeError,):
                print("请检查临时文件", temp)
        if owned:
            owned.close()


def release_files(restore=False, restore_211=False, restore_212=False, restore_213=False, restore_214=False, restore_215=False):
    if sum((restore, restore_211, restore_212, restore_213, restore_214, restore_215)) > 1:
        raise ValueError("只能选择一个回退版本")
    version, sfo, suffix = (("2.1", b"02.10", "21") if restore else
                            ("2.1.1", b"02.11", "211") if restore_211 else
                            ("2.1.2", b"02.12", "212") if restore_212 else
                            ("2.1.3", b"02.13", "213") if restore_213 else
                            ("2.1.4", b"02.14", "214") if restore_214 else
                            ("2.1.5", b"02.15", "215") if restore_215 else
                            (None, b"02.16", "216"))
    folder = ROOT / "backups" / version if version else DIST
    names = ["VitaCloudSave.vpk", "vitacloud_ui.suprx", "vitacloud_shell.suprx"]
    hashes = json.loads((folder / "sha256.json").read_text(encoding="utf8"))
    files = [(folder / name).read_bytes() for name in names]
    for name, data in zip(names, files):
        if hashlib.sha256(data).hexdigest() != hashes[name]:
            raise RuntimeError("产物校验不通过 " + name)
    with zipfile.ZipFile(io.BytesIO(files[0])) as z:
        if z.testzip() or sfo not in z.read("sce_sys/param.sfo"):
            raise RuntimeError("安装包版本或完整性错误")
    return dict(zip(["/ux0:/VPK/VitaCloudSave.vpk",
                     "/ux0:/data/VitaCloudSave/vitacloud_ui_" + suffix + ".suprx",
                     "/ur0:/tai/vitacloud_shell.suprx"], files))


def ensure_plugin_in_config(config_text: str, plugin_line: str) -> tuple[str, bool]:
    section = ""
    for raw in config_text.splitlines():
        value = raw.split("#", 1)[0].strip().lower()
        if value.startswith("*"):
            section = value
        elif section == "*main" and value == plugin_line.lower():
            return config_text, False

    lines = config_text.splitlines()
    out = []
    inserted = False
    for line in lines:
        out.append(line)
        if not inserted and line.split("#", 1)[0].strip().lower() == "*main":
            out.append(plugin_line)
            inserted = True

    if not inserted:
        out.append("")
        out.append("*main")
        out.append(plugin_line)

    return "\n".join(out) + "\n", True


def main() -> None:
    parser = argparse.ArgumentParser(description="Push VitaCloudSave to PS Vita via VitaShell FTP")
    parser.add_argument("--ip", required=True, help="PS Vita IP shown in VitaShell FTP")
    parser.add_argument("--port", type=int, default=1337, help="VitaShell FTP port (default: 1337)")
    parser.add_argument("--user", default="", help="Optional WebDAV username to prefill config.ini")
    parser.add_argument("--password", default="", help="Optional WebDAV app password to prefill config.ini")
    parser.add_argument("--webdav-url", default="https://dav.jianguoyun.com/dav", help="WebDAV URL")
    parser.add_argument("--no-config-txt", action="store_true", help="Do not modify tai/config.txt automatically")
    rollback = parser.add_mutually_exclusive_group()
    rollback.add_argument("--restore-215", action="store_true", help="Restore verified 2.1.5 files")
    rollback.add_argument("--restore-214", action="store_true", help="Restore verified 2.1.4 files")
    rollback.add_argument("--restore-213", action="store_true", help="Restore verified 2.1.3 files")
    rollback.add_argument("--restore-212", action="store_true", help="Restore verified 2.1.2 files")
    rollback.add_argument("--restore-211", action="store_true", help="Restore verified 2.1.1 files")
    rollback.add_argument("--restore-21", action="store_true", help="Restore verified 2.1 files, leave configuration alone")
    parser.add_argument("--enable-plugin", action="store_true", help="Add Shell entry to *main (opt in)")
    args = parser.parse_args()
    restoring = args.restore_21 or args.restore_211 or args.restore_212 or args.restore_213 or args.restore_214 or args.restore_215
    if (args.no_config_txt or restoring) and args.enable_plugin:
        parser.error("回退或保留配置模式下不能同时修改 tai 配置")
    if bool(args.user) != bool(args.password) or (restoring and args.user):
        parser.error("预配置需要账号和密码，回退时不允许修改")
    targets = release_files(args.restore_21, args.restore_211, args.restore_212, args.restore_213, args.restore_214, args.restore_215)

    def connect():
        ftp = ftplib.FTP()
        ftp.connect(args.ip, args.port, timeout=25)
        ftp.login()
        return ftp

    print(f"连接 VitaShell FTP {args.ip}:{args.port} ...", flush=True)
    ftp = connect()
    try:
        for path in ("/ux0:/VPK", "/ux0:/data/VitaCloudSave", "/ur0:/tai"):
            ftp_mkdir_p(ftp, path)
        if args.user:
            if not args.webdav_url.startswith("https://") or any(
                    len(v.encode()) >= limit or "\n" in v or "\r" in v
                    for v,limit in [(args.webdav_url,256),(args.user,128),(args.password,128)]):
                parser.error("请检查 HTTPS 地址和配置字段长度")
            targets["/ux0:/data/VitaCloudSave/config.ini"] = (
                f"webdav_url={args.webdav_url}\nremote_root=VitaCloudSave\n"
                f"username={args.user}\npassword={args.password}\ndevice_name=PSVita-3.65\n"
                "max_history=5\nverify_ssl=1\n").encode()
        if args.enable_plugin:
            for path in ["/ux0:/tai/config.txt","/ur0:/tai/config.txt"]:
                try:
                    raw = existing(ftp, path)
                except ftplib.error_perm as error:
                    if not str(error).startswith("550"):
                        raise
                    raw = None
                if raw is not None:
                    new, changed = ensure_plugin_in_config(raw.decode("utf-8-sig"),"ur0:tai/vitacloud_shell.suprx")
                    if changed:
                        targets[path] = new.encode()
                    break
            else:
                raise RuntimeError("未找到 tai/config.txt，未部署")
        deploy_verified(ftp, targets, connect)
        print("\n✅ 推送完成！接下来在 PSV 上操作：")
        print("  1. 在 VitaShell 中进入 ux0:/VPK/，点击安装 VitaCloudSave.vpk（提示扩展权限选「是」）")
        print("  2. 重启 PS Vita 让 SceShell 插件生效")
        print("  3. 打开任意游戏的 LiveArea，点击顶部官方 PS+ 云存档图标测试！")
    finally:
        try:
            ftp.quit()
        except Exception:
            pass


if __name__ == "__main__":
    main()
