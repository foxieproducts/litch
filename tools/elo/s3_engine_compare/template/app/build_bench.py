from pathlib import Path
import os
import re
import subprocess
import sys
Import("env")
serial = os.environ.get("BENCH_DEVICE_SERIAL", "")
if not re.fullmatch(r"[0-9a-f]{12}", serial):
    raise RuntimeError("Set BENCH_DEVICE_SERIAL to the authorized board MAC as 12 lowercase hex digits")
env.Append(CPPDEFINES=[("BENCH_DEVICE_SERIAL", env.StringifyMacro(serial))])
app = Path(env.subst("$PROJECT_DIR"))
source = (app / "boards").resolve().parent
frozen = "945f90dd2fa673a4e3337d355dfc0ce81942c487"
pin = "25c87bb57226b13ae3d5e205f980ccbe1eb419f0"
for repo, expected in ((source, frozen), (source / "lib/litch-max", pin)):
    if subprocess.check_output(["git", "-C", str(repo), "rev-parse", "HEAD"], text=True).strip() != expected:
        raise RuntimeError("wrong source pin: " + str(repo))
subprocess.run([sys.executable, str(source / "tools/pio/verify_litch_max.py"), str(source), "--source-sha", frozen], check=True)
env.Append(CPPPATH=[str(source / "include"), str(app.parent / "bridge")])
build_env_name = env.subst("$PIOENV")
if build_env_name != "bench-driver-check":
    default_archive = app.parent / "bridge/target/xtensa-esp32s3-none-elf/release/liblitch_rust_bench.a"
    archive = Path(os.environ.get("LITCH_BENCH_RUST_ARCHIVE", default_archive)).resolve(strict=True)
    toolbin = Path(env.PioPlatform().get_package_dir("toolchain-xtensa-esp32s3")) / "bin"
    sections = subprocess.check_output([str(toolbin / "xtensa-esp32s3-elf-objdump"), "-h", str(archive)], text=True)
    has_rwtext = bool(re.search(r"\s\.rwtext\s", sections))
    iram = os.environ.get("LITCH_BENCH_RUST_IRAM", "0")
    if iram not in ("0", "1") or has_rwtext != (iram == "1"):
        raise RuntimeError("IRAM archive/flag mismatch; see benchmark README")
    if iram == "1":
        converted = Path(env.subst("$BUILD_DIR")) / "litch_rust_nnue_iram.a"
        converted.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([str(toolbin / "xtensa-esp32s3-elf-objcopy"),
            "--rename-section", ".rwtext.literal=.iram1.litch_rust_nnue.literal",
            "--rename-section", ".rwtext=.iram1.litch_rust_nnue", str(archive), str(converted)], check=True)
        archive = converted
    env.Append(LIBS=[env.File(str(archive))])
    env.Depends("$BUILD_DIR/${PROGNAME}.elf", str(archive))
def optimize_source(build_env, node):
    chosen = {source / "lib/litch-max/src/classic_chess_evaluation.cpp", app / "src/row_dot.cpp"}
    target = Path(node.srcnode().get_abspath()).resolve()
    if target.as_posix().endswith("/cores/esp32/main.cpp"):
        return None
    full = build_env_name == "bench-o3" and (source / "lib/litch-max").resolve() in target.parents
    if not full and target not in {p.resolve() for p in chosen}:
        return node
    flags = [flag for flag in build_env.get("CCFLAGS", []) if not str(flag).startswith("-O")]
    return build_env.Object(node, CCFLAGS=flags + ["-O3"])
env.AddBuildMiddleware(optimize_source)
