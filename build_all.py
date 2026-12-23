#!/usr/bin/env python3
"""Cross-compile VitaCloudSave (PFS kernel/user modules + companion VPK) using local VitaSDK on Windows."""
import hashlib
import json
import zipfile
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
from tools.toolchain import VITASDK, CMAKE, NINJA, ENV


def run(cmd: list[str], cwd: Path | None = None) -> None:
    print(">>", " ".join(str(x) for x in cmd), flush=True)
    res = subprocess.run([str(x) for x in cmd], cwd=cwd, env=ENV)
    if res.returncode != 0:
        sys.exit(res.returncode)


def cmake_build(src_dir: Path, build_dir: Path) -> None:
    run([
        CMAKE, f"-DCMAKE_MAKE_PROGRAM={NINJA.as_posix()}", "-S", src_dir, "-B", build_dir, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={(VITASDK / 'share' / 'vita.toolchain.cmake').as_posix()}",
    ])
    run([CMAKE, "--build", build_dir, "-j", "2"])


def build_stubs(elf_path: Path, exports_yml: Path, stub_dir: Path, lib_name: str, is_kernel: bool) -> None:
    stub_dir.mkdir(parents=True, exist_ok=True)
    stub_yml = stub_dir.parent / "stubs.yml"
    cmd = [VITASDK / "bin" / "vita-elf-export.exe", "user" if not is_kernel else "kernel", elf_path, exports_yml, stub_yml]
    run(cmd)
    run([VITASDK / "bin" / "vita-libs-gen.exe", stub_yml, stub_dir])

    as_bin = VITASDK / "bin" / "arm-vita-eabi-as.exe"
    ar = VITASDK / "bin" / "arm-vita-eabi-ar.exe"
    ranlib = VITASDK / "bin" / "arm-vita-eabi-ranlib.exe"

    # Assemble all generated .S files exactly as vita-libs-gen's Makefile does (no GNU make needed!)
    s_files = sorted(stub_dir.glob("*.S"))
    if not s_files:
        raise RuntimeError(f"No .S stub files generated in {stub_dir}")

    norm_objs = []
    weak_objs = []
    for sf in s_files:
        obj = sf.with_suffix(".o")
        wobj = sf.with_suffix(".wo")
        run([as_bin, "--defsym", "GEN_WEAK_EXPORTS=0", sf, "-o", obj])
        run([as_bin, "--defsym", "GEN_WEAK_EXPORTS=1", sf, "-o", wobj])
        norm_objs.append(obj)
        weak_objs.append(wobj)

    norm_a = stub_dir / f"lib{lib_name}_stub.a"
    if norm_a.exists():
        norm_a.unlink()
    run([ar, "cru", norm_a, *norm_objs])
    run([ranlib, norm_a])

    weak_a = stub_dir / f"lib{lib_name}_stub_weak.a"
    if weak_a.exists():
        weak_a.unlink()
    run([ar, "cru", weak_a, *weak_objs])
    run([ranlib, weak_a])


def main() -> None:
    (ROOT/"build").mkdir(exist_ok=True)
    ENV["TMP"] = ENV["TEMP"] = str(ROOT/"build")
    for dep in ["sysroot/lib/libcurl.a","paf_sysroot/lib/libScePaf_stub_weak.a","certs/cacert.pem"]:
        if not (ROOT/"third_party"/dep).exists():
            raise SystemExit(f"缺少 {dep}，请参考 docs/BUILD.md 恢复依赖")
    # 0. Generate LiveArea 8-bit PNG assets
    run([sys.executable, ROOT / "tools" / "gen_assets.py"])

    # 1. Build PFS kernel helper module + kernel stubs
    pk_build = ROOT / "build" / "pfs_kernel"
    cmake_build(ROOT / "modules" / "pfs_kernel", pk_build)
    build_stubs(
        pk_build / "vcs_pfs_kernel",
        ROOT / "modules" / "pfs_kernel" / "exports.yml",
        pk_build / "stubs",
        "VcsPfsKernel",
        is_kernel=True,
    )

    # 2. Build PFS user helper module + user stubs
    pu_build = ROOT / "build" / "pfs_user"
    cmake_build(ROOT / "modules" / "pfs_user", pu_build)
    build_stubs(
        pu_build / "vcs_pfs_user",
        ROOT / "modules" / "pfs_user" / "exports.yml",
        pu_build / "stubs",
        "VcsPfsUser",
        is_kernel=False,
    )

    # 3. Build VitaCloudSave.vpk
    app_build = ROOT / "build" / "app"
    cmake_build(ROOT / "app", app_build)

    # 4. Build native SceShell LiveArea hijack plugin (vitacloud_shell.suprx)
    shell_build = ROOT / "build" / "native_shell"
    cmake_build(ROOT / "native_shell", shell_build)

    # 5. Build native Sony RCO online storage overlay (vitacloud_ui.suprx)
    ui_build = ROOT / "build" / "native_ui"
    cmake_build(ROOT / "native_ui", ui_build)

    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    vpk_dst = dist / "VitaCloudSave.vpk"
    vpk_dst.write_bytes((app_build / "VitaCloudSave.vpk").read_bytes())

    suprx_dst = dist / "vitacloud_shell.suprx"
    suprx_dst.write_bytes((shell_build / "vitacloud_shell.suprx").read_bytes())

    ui_dst = dist / "vitacloud_ui.suprx"
    ui_dst.write_bytes((ui_build / "vitacloud_ui.suprx").read_bytes())

    with zipfile.ZipFile(vpk_dst) as bundle:
        if bundle.testzip() or b"02.16" not in bundle.read("sce_sys/param.sfo"):
            raise RuntimeError("VPK 损坏或版本不一致")
        for path, source in [("eboot.bin",app_build/"eboot.bin"),
            ("sce_module/vcs_pfs_kernel.skprx", pk_build/"vcs_pfs_kernel.skprx"),
            ("sce_module/vcs_pfs_user.suprx", pu_build/"vcs_pfs_user.suprx"),
            ("data/cacert.pem", ROOT/"third_party/certs/cacert.pem")]:
            if bundle.read(path)!=source.read_bytes():
                raise RuntimeError("打包内容过期 " + path)
    if b"vitacloud_ui_216.suprx" not in (shell_build/"vitacloud_shell_native").read_bytes():
        raise RuntimeError("Shell 与 UI 的路径不匹配")
    hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (vpk_dst,suprx_dst,ui_dst)}
    (dist/"sha256.json").write_text(json.dumps(hashes,indent=2),encoding="utf8")
    print(f"\n✅ Build succeeded:")
    print(f"   - {vpk_dst} ({vpk_dst.stat().st_size // 1024} KB)")
    print(f"   - {suprx_dst} ({suprx_dst.stat().st_size // 1024} KB)")
    print(f"   - {ui_dst} ({ui_dst.stat().st_size // 1024} KB)")


if __name__ == "__main__":
    main()
