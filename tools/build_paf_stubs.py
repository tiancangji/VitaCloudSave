#!/usr/bin/env python3
"""
Build ScePaf and SceCommonGuiDialog headers + weak stub libraries into
third_party/paf_sysroot/ using local VitaSDK (Windows, no host C++ compiler needed).
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAF_DIR = ROOT / "third_party" / "paf"
COMP_DIR = PAF_DIR / "vitasdk-paf-component-master"
RE_SRC = PAF_DIR / "ScePaf-RE-patched"
SYSROOT = ROOT / "third_party" / "paf_sysroot"
BUILD_DIR = ROOT / "build" / "paf_stubs"

from toolchain import VITASDK, ENV


def run(cmd: list, cwd: Path | None = None) -> None:
    print(">>", " ".join(str(x) for x in cmd), flush=True)
    r = subprocess.run([str(x) for x in cmd], cwd=cwd, env=ENV)
    if r.returncode != 0:
        sys.exit(r.returncode)


def compute_nid(sym: str, suffix: str) -> str:
    h = hashlib.sha1((sym + suffix).encode("utf-8")).digest()
    val = int.from_bytes(h[:4], "little")
    return f"0x{val:08X}"


def parse_emd(path: Path) -> dict:
    lib_name = None
    lib_nid = None
    suffix = ""
    functions = []
    variables = []

    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r'^Library:\s+(\S+)\s+nidsuffix:\s+"([^"]*)"', line)
        if m:
            lib_name = m.group(1)
            suffix = m.group(2)
            continue
        m = re.match(r"^Library:\s+(\S+)\s+libnamenid:\s+(0x[0-9A-Fa-f]+)", line)
        if m:
            lib_name = m.group(1)
            lib_nid = m.group(2)
            continue
        m = re.match(r"^Library:\s+(\S+)\s+(function|variable):\s+(\S+)(?:\s+nidvalue:\s+(0x[0-9A-Fa-f]+))?", line)
        if m:
            lib_name = m.group(1)
            kind = m.group(2)
            sym = m.group(3)
            nid = m.group(4) if m.group(4) else compute_nid(sym, suffix)
            if kind == "function":
                functions.append((sym, nid))
            else:
                variables.append((sym, nid))

    if not lib_name or not lib_nid:
        raise RuntimeError(f"Failed to parse library header in {path}")
    return {
        "name": lib_name,
        "nid": lib_nid,
        "functions": functions,
        "variables": variables,
    }


def adapt_headers(include: Path) -> None:
    """Apply the additional 2.1.6 declarations after the upstream VitaSDK patch."""
    edits = {
        "common_gui_dialog.h": [
            ("#include <kernel.h>", "#include <psp2/kernel/processmgr.h>"),
            ("#include <appmgr.h>", "#include <psp2/appmgr.h>\n\n#ifndef SCE_APPMGR_APP_ID_THIS\n"
             "#define SCE_APPMGR_APP_ID_THIS (-2)\n#endif"),
            ("m_func(instance_slot, type, m_data);\n\t\t\t\t}",
             "m_func(instance_slot, type, m_data);\n\t\t\t\t}\n\t\t\t\treturn 0;"),
        ],
        "paf/plugin.h": [
            ("return locale;\n\t\t}", "return locale;\n\t\t}\n\n"
             "\t\tint32_t GetDrawPriority() const\n\t\t{\n\t\t\treturn draw_priority;\n\t\t}\n\n"
             "\t\tgraph::SurfacePool *GetSurfacePool() const\n\t\t{\n\t\t\treturn surface_pool;\n\t\t}"),
        ],
        "paf/math/math.h": [
            ("class v3 {\n\t\tpublic:", "class v3 {\n\t\tpublic:\n\t\t\tv3() {}\n"
             "\t\t\tv3(float x, float y, float z) {\n\t\t\t\t_impl.x = x;\n\t\t\t\t_impl.y = y;\n"
             "\t\t\t\t_impl.z = z;\n\t\t\t\t_impl.w = 0.0f;\n\t\t\t}"),
        ],
        "paf/std/vector": [("#include <paf/std/memory>", "#include <limits>\n#include <paf/std/memory>")],
        "paf/widget/w_image_button.h": [
            ("virtual ~ImageButton();", "virtual ~ImageButton();\n\n"
             "\t\t\tvirtual int32_t SetTexture(intrusive_ptr<graph::Surface> const& surf, int32_t obj, uint32_t sce_paf_index);"),
        ],
    }
    for name, changes in edits.items():
        path = include / name
        text = path.read_text(encoding="utf8")
        for old, new in changes:
            if new in text:
                continue
            if text.count(old) != 1:
                raise RuntimeError(f"Unexpected upstream header: {name}")
            text = text.replace(old, new)
        path.write_text(text, encoding="utf8", newline="\n")


def main() -> None:
    ENV["GIT_CEILING_DIRECTORIES"] = str(PAF_DIR)
    # 1. Prepare patched ScePaf-RE headers (at exact commit expected by vitasdk_2.patch)
    if not RE_SRC.exists() or not COMP_DIR.exists():
        raise SystemExit("Missing pinned PAF inputs. Run tools/fetch_dependencies.py in a fresh tree.")
    patch_marker = RE_SRC / ".patched_vitasdk_2"
    if not patch_marker.exists():
        patch_file = COMP_DIR / "vitasdk_2.patch"
        run(["git", "apply", "--no-index", "-p2", "--directory=include", str(patch_file)], cwd=RE_SRC)
        patch_marker.write_text("ok\n", encoding="utf-8")

    # 2. Generate ScePaf.yml from .emd files
    modules = {
        "ScePaf": [
            "ScePafCommon.emd",
            "ScePafThread.emd",
            "ScePafAutoTestTty.emd",
            "ScePafMisc.emd",
            "ScePafLowlayer.emd",
            "ScePafWidget.emd",
            "ScePafStdc.emd",
            "ScePafGraphics.emd",
            "ScePafResource.emd",
            "ScePafToplevel.emd",
        ],
        "SceCommonGuiDialog": [
            "SceCommonGuiDialog.emd",
        ],
    }

    lines = ["version: 2", "firmware: 3.60", "modules:"]
    lib_dir = RE_SRC / "lib"
    for mod_name, emd_list in modules.items():
        lines.append(f"  {mod_name}:")
        lines.append("    libraries:")
        for emd_name in emd_list:
            parsed = parse_emd(lib_dir / emd_name)
            lines.append(f"      {parsed['name']}:")
            lines.append("        kernel: false")
            lines.append(f"        nid: {parsed['nid']}")
            if parsed["functions"]:
                lines.append("        functions:")
                seen = set()
                for sym, nid in parsed["functions"]:
                    if sym in seen:
                        continue
                    seen.add(sym)
                    lines.append(f"          {sym}: {nid}")
            if parsed["variables"]:
                lines.append("        variables:")
                seen = set()
                for sym, nid in parsed["variables"]:
                    if sym in seen:
                        continue
                    seen.add(sym)
                    lines.append(f"          {sym}: {nid}")

    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    yml_path = BUILD_DIR / "ScePaf.yml"
    yml_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Generated {yml_path} ({len(lines)} lines)")

    # 3. Reuse existing gen/ and o/ if already generated, only assemble missing weak .o with low CPU (max_workers=2)
    gen_dir = BUILD_DIR / "g"
    if not gen_dir.exists() or not list(gen_dir.glob("*.S")):
        gen_dir.mkdir(parents=True, exist_ok=True)
        run([VITASDK / "bin" / "vita-libs-gen-2.exe", f"-yml={yml_path}", f"-output={gen_dir}", "-cmake=true"])

    all_s = sorted(p.name for p in gen_dir.glob("*.S"))
    targets: dict[str, list[str]] = {}
    for mod_name in modules.keys():
        mod_files = [f for f in all_s if f.startswith(mod_name + "_")]
        targets[f"{mod_name}_stub_weak"] = mod_files

    from concurrent.futures import ThreadPoolExecutor

    gcc = str(VITASDK / "bin" / "arm-vita-eabi-gcc.exe")
    ar = str(VITASDK / "bin" / "arm-vita-eabi-ar.exe")
    ranlib = str(VITASDK / "bin" / "arm-vita-eabi-ranlib.exe")

    obj_root = BUILD_DIR / "o"
    obj_root.mkdir(parents=True, exist_ok=True)

    out_libs_dir = BUILD_DIR / "libs"
    if out_libs_dir.exists():
        shutil.rmtree(out_libs_dir)
    out_libs_dir.mkdir(parents=True)

    unique_s = sorted({f for flist in targets.values() for f in flist})
    idx_map = {f: i for i, f in enumerate(unique_s)}
    missing = [(i, f) for i, f in enumerate(unique_s) if not (obj_root / f"w{i}.o").exists()]
    print(f"Assembling {len(missing)} remaining weak stub .S files (low-CPU mode)...", flush=True)

    def assemble_one(item: tuple[int, str]) -> None:
        idx, fname = item
        src = str(gen_dir / fname)
        o_weak = str(obj_root / f"w{idx}.o")
        r2 = subprocess.run([gcc, "-DGEN_WEAK_EXPORTS=1", "-c", src, "-o", o_weak], env=ENV)
        if r2.returncode != 0:
            raise RuntimeError(f"Failed assembling weak {fname}")

    with ThreadPoolExecutor(max_workers=2) as pool:
        list(pool.map(assemble_one, missing))

    for tname, flist in targets.items():
        objs = [str(obj_root / f"w{idx_map[f]}.o") for f in flist]
        rsp = obj_root / f"{tname}.rsp"
        rsp.write_text("\n".join('"' + o.replace("\\", "/") + '"' for o in objs) + "\n", encoding="utf-8")
        lib_path = out_libs_dir / f"lib{tname}.a"
        run([ar, "crD", lib_path, f"@{rsp}"])
        run([ranlib, "-D", lib_path])

    # 4. Install headers + libs into third_party/paf_sysroot/
    if SYSROOT.exists():
        shutil.rmtree(SYSROOT)
    (SYSROOT / "include" / "psp2").mkdir(parents=True)
    (SYSROOT / "lib").mkdir(parents=True)

    shutil.copytree(RE_SRC / "include", SYSROOT / "include", dirs_exist_ok=True)
    shutil.copy2(COMP_DIR / "include" / "map", SYSROOT / "include" / "paf" / "std" / "map")
    shutil.copy2(COMP_DIR / "include" / "math.h", SYSROOT / "include" / "paf" / "math" / "math.h")
    shutil.copy2(COMP_DIR / "include" / "paf.h", SYSROOT / "include" / "psp2" / "paf.h")

    adapt_headers(SYSROOT / "include")
    copied_libs = []
    for a in sorted(out_libs_dir.glob("*.a")):
        shutil.copy2(a, SYSROOT / "lib" / a.name)
        copied_libs.append(a.name)

    print(f"\n✅ Built PAF sysroot at {SYSROOT}:")
    for n in copied_libs:
        print(f"   - {n}")


if __name__ == "__main__":
    main()
