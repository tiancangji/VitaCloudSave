"""Local VitaSDK and Python environment, with command-line overrides."""
import os
import shutil
import sys
from pathlib import Path

def find(name, *locations):
    explicit = os.environ.get(name.upper())
    options = [explicit] if explicit else [*locations, shutil.which(name)]
    for candidate in options:
        if candidate and Path(candidate).is_file():
            return Path(candidate).resolve()
    raise SystemExit(f"缺少 {name}，请安装或设置 {name.upper()} 环境变量")

sdk_cc = shutil.which("arm-vita-eabi-gcc")
VITASDK = Path(os.environ.get("VITASDK") or
               (Path(sdk_cc).parent.parent if sdk_cc else r"D:\VitaSDK"))
CMAKE = find("cmake", Path(sys.prefix)/"Lib/site-packages/cmake/data/bin/cmake.exe")
NINJA = find("ninja", Path(sys.executable).parent/"ninja.exe")
ENV = os.environ.copy()
ENV["VITASDK"] = VITASDK.as_posix()
ENV["PYTHONUTF8"] = "1"
ENV["PYTHONDONTWRITEBYTECODE"] = "1"
ENV["PATH"] = os.pathsep.join(str(x) for x in [VITASDK/"bin", NINJA.parent, CMAKE.parent, ENV.get("PATH","")])
