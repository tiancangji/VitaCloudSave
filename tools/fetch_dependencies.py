"""Fetch pinned upstream inputs for a fresh Windows build, without private archives."""
from pathlib import Path, PurePosixPath
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "docs/public-dependencies.json"
DEST = ROOT / "third_party"
BUILD = ROOT / "build"


def download(cache, name, entry, offline):
    path = cache / name
    if not path.exists():
        if offline:
            raise SystemExit(f"缓存缺失 {name}")
        print("下载", name, flush=True)
        with urllib.request.urlopen(entry["url"], timeout=90) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != entry["sha256"]:
            raise SystemExit(f"下载校验失败 {name}")
        with path.open("xb") as out:
            out.write(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != entry["sha256"]:
        raise SystemExit(f"缓存校验失败 {path}")
    return path


def put(base, relative, data):
    path = base / relative
    if not path.resolve().is_relative_to(base.resolve()) or ":" in str(relative):
        raise ValueError(relative)
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        if path.read_bytes() != data:
            raise SystemExit(f"保留原文件，请换用全新源码目录：{path}")
    else:
        with path.open("xb") as out:
            out.write(data)


def prepare(files):
    for name, file in files.items():
        if name.endswith(".pkg.tar.xz"):
            with tarfile.open(file) as archive:
                for member in archive:
                    path = PurePosixPath(member.name)
                    if not member.isfile() or not path.is_relative_to("arm-vita-eabi"):
                        continue
                    relative = path.relative_to("arm-vita-eabi")
                    if relative.parts[0] == "include" or relative.suffix == ".a":
                        put(DEST / "sysroot", relative, archive.extractfile(member).read())
        elif name == "cacert.pem":
            put(DEST / "certs", name, file.read_bytes())
        else:
            folder = {"component.zip": "vitasdk-paf-component-master",
                      "headers.zip": "ScePaf-RE-patched"}[name]
            with zipfile.ZipFile(file) as archive:
                for item in archive.infolist():
                    path = PurePosixPath(item.filename)
                    if item.is_dir() or len(path.parts) < 2:
                        continue
                    relative = PurePosixPath(*path.parts[1:])
                    if relative.parts[0] in ("include", "lib", "vitasdk_2.patch", "LICENSE"):
                        put(DEST / "paf" / folder, relative, archive.read(item))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=BUILD / "downloads")
    parser.add_argument("--offline", action="store_true")
    args = parser.parse_args()
    if DEST.exists() and any(DEST.iterdir()):
        raise SystemExit("third_party 已存在，请在全新源码目录运行，不覆盖本地依赖。")
    if (BUILD / "paf_stubs").exists():
        raise SystemExit("检测到旧 PAF 缓存，请在全新源码目录运行。")
    args.cache.mkdir(parents=True, exist_ok=True)
    inputs = json.loads(LOCK.read_text(encoding="utf8"))
    files = {key: download(args.cache, key, item, args.offline) for key, item in inputs.items()}
    print("已校验输入", len(files), flush=True)
    prepare(files)
    BUILD.mkdir(exist_ok=True)
    env = dict(os.environ, TEMP=str(BUILD), TMP=str(BUILD), PYTHONUTF8="1")
    subprocess.run([sys.executable, "-X", "utf8", "-B", ROOT / "tools/build_paf_stubs.py"],
                   cwd=ROOT, env=env, check=True)
    (DEST / ".public-build").write_text("1\n", encoding="ascii")
    subprocess.run([sys.executable, "-X", "utf8", "-B", ROOT / "tools/dependencies.py"],
                   cwd=ROOT, env=env, check=True)
    print("公开依赖准备完成")


if __name__ == "__main__":
    main()
