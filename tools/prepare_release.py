"""Create a local GitHub candidate from an explicit allowlist. No network or Git writes."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import zipfile

from deploy_psv import release_files

ROOT = Path(__file__).resolve().parents[1]
VERSION = "2.1.6"
NAME = f"VitaCloudSave-v{VERSION}"
PTHREAD = "aa9a8de5b7dafe859b3501f6b8249b9ef6c90771b706f4b596a26a03e79e2a71"
VPK_FILES = {
    "eboot.bin", "sce_sys/param.sfo", "sce_sys/icon0.png", "data/cacert.pem",
    "sce_sys/livearea/contents/bg.png", "sce_sys/livearea/contents/startup.png",
    "sce_sys/livearea/contents/template.xml", "sce_module/vcs_pfs_kernel.skprx",
    "sce_module/vcs_pfs_user.suprx",
}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def checksums(files):
    return "".join(f"{digest(data)}  {name}\n" for name, data in sorted(files.items())).encode()


def write_zip(path, files):
    with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as z:
        for name, data in sorted(files.items()):
            info = zipfile.ZipInfo(name)
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(path) as z:
        if z.testzip() or z.namelist() != sorted(files) or any(z.read(k) != v for k,v in files.items()):
            raise RuntimeError(f"ZIP verification failed: {path.name}")


def sources():
    files = {}
    for name in (ROOT/"docs/source-files.txt").read_text(encoding="utf8").splitlines():
        p = ROOT / name
        if (not p.resolve().is_relative_to(ROOT) or p.is_symlink() or not p.is_file()
                or name in files or "\\" in name or ":" in name or ".." in PurePosixPath(name).parts
                or PurePosixPath(name).parts[0] in {".git","build","dist","archive","release","third_party","backups"}
                or p.suffix.lower() in {".vpk",".zip",".ini",".log",".suprx",".skprx",".bak",".pem"}):
            raise ValueError(f"Invalid public source path: {name}")
        files[name] = p.read_bytes()
    for name, data in files.items():
        if not name.endswith(".md"):
            continue
        for ref in re.findall(r"\]\(([^)#\s]+)", data.decode("utf8")):
            if ref.startswith(("http://", "https://")):
                continue
            target = (ROOT/name).parent.joinpath(ref).resolve().relative_to(ROOT).as_posix()
            if target not in files:
                raise ValueError(f"Missing link: {name} -> {ref}")
    return files


def player(files, pthread):
    binaries = release_files()
    bundle = {path.lstrip("/").replace(":/","/"):data for path,data in binaries.items()}
    with zipfile.ZipFile(ROOT/"dist/VitaCloudSave.vpk") as vpk:
        if sorted(vpk.namelist()) != sorted(VPK_FILES):
            raise ValueError("Unexpected VPK contents")
    if digest(pthread) != PTHREAD:
        raise ValueError("Wrong pthread source archive, see docs/BUILD.md")
    bundle["sources/pthread-embedded-11d2e572.zip"] = pthread
    for key, data in files.items():
        if key.startswith("licenses/") or key in {"LICENSE","THIRD_PARTY_NOTICES.md","CHANGELOG.md"}:
            bundle[key] = data
        if key.startswith("docs/screenshots/") or (key.startswith("docs/") and key.endswith(".md")):
            bundle[key] = data
        if key in ("docs/dependencies.json","docs/public-dependencies.json","docs/public-files.json"):
            bundle[key] = data
    for label, key in (("安装说明","INSTALL"),("使用教程","CONFIGURATION"),("常见问题","TROUBLESHOOTING")):
        text = files[f"docs/{key}.md"].decode("utf8").replace("\r\n", "\n")
        text = re.sub(r"!\[([^\]]+)\]\((screenshots/[^)]+)\)", r"插图见 docs/\2", text)
        text = re.sub(r"\[([^\]]+)\]\((\w+\.md)\)",r"\1（docs/\2）",text)
        text = text.split("## 可选的电脑部署")[0].replace("```text\n","").replace("```ini\n","")
        text = re.sub(r"^#+ ", "", text, flags=re.MULTILINE).replace("**", "").replace("`", "")
        text = re.sub(r"^\|[ |:-]+\|\n", "", text, flags=re.MULTILINE)
        bundle[label+".txt"] = text.strip().replace("\n","\r\n").encode("utf-8-sig")
    bundle["SHA256.txt"] = checksums(bundle)
    return bundle


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pthread-source", type=Path, required=True)
    parser.add_argument("--out", type=Path, default=ROOT / "release" / f"v{VERSION}")
    args = parser.parse_args()
    files = sources()
    package = player(files, args.pthread_source.read_bytes())
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    for name, data in files.items():
        p = out / "github" / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    write_zip(out / f"{NAME}-source.zip", {f"{NAME}/{k}":v for k,v in files.items()})
    write_zip(out / f"{NAME}.zip", package)
    (out/"RELEASE.md").write_bytes(files["docs/RELEASE.md"])
    (out/"SHA256SUMS.txt").write_bytes(checksums({f.name:f.read_bytes() for f in out.glob("*.zip")}))
    print(f"Verified {len(files)} source and {len(package)} player files in {out}")


if __name__ == "__main__":
    main()
