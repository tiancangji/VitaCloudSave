"""Check pinned build inputs or restore a trusted local dependency archive."""
from pathlib import Path
import argparse
import hashlib
import json
import zipfile

ROOT=Path(__file__).resolve().parents[1]
MANIFEST=ROOT/"docs/dependencies.json"
def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--restore", type=Path)
    args=parser.parse_args()
    manifest = ROOT/"docs/public-files.json" if (ROOT/"third_party/.public-build").exists() else MANIFEST
    hashes=json.loads(manifest.read_text(encoding="utf8"))
    if args.restore:
        with zipfile.ZipFile(args.restore) as z:
            for key, expected in hashes.items():
                path=ROOT/key
                if not path.exists():
                    data=z.read(key)
                    if hashlib.sha256(data).hexdigest()!=expected:
                        raise SystemExit("依赖版本不一致 " + key)
                    path.parent.mkdir(parents=True,exist_ok=True)
                    with path.open("xb") as f:
                        f.write(data)
    for key, expected in hashes.items():
        path=ROOT/key
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest()!=expected:
            raise SystemExit("缺少依赖或版本不一致 " + key)
    print("已核对依赖文件",len(hashes))
if __name__=="__main__":
    main()
