"""使用 CMake 的 GCC/MinGW 编译数据库，逐个检查 src 和 tests 下的自有头文件。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]


def arguments(entry: dict) -> list[str]:
    """优先使用参数数组。Windows 命令行按原生规则处理反斜杠和带空格的路径。"""
    if "arguments" in entry:
        return entry["arguments"]
    if os.name != "nt":
        return shlex.split(entry["command"])

    import ctypes

    split = ctypes.windll.shell32.CommandLineToArgvW
    split.restype = ctypes.POINTER(ctypes.c_wchar_p)
    count = ctypes.c_int()
    values = split(entry["command"], ctypes.byref(count))
    if not values:
        raise ctypes.WinError()
    try:
        return values[:count.value]
    finally:
        ctypes.windll.kernel32.LocalFree(values)


def syntax_command(entry: dict) -> list[str]:
    """只保留预处理、语言和平台选项，排除预编译头、强制包含、源文件和输出路径。"""
    args = iter(arguments(entry))
    command = [next(args), "-std=c++20"]
    for arg in args:
        if arg in ("-D", "-U", "-I", "-isystem", "-iquote", "--sysroot"):
            command.extend((arg, next(args)))
        elif arg.startswith(("-D", "-U", "-I", "-isystem", "-iquote", "-std=", "-m", "--sysroot=")):
            command.append(arg)
    return command + ["-fsyntax-only", "-fmax-errors=6", "-x", "c++", "-"]


def check(header: Path, entry: dict) -> bool:
    """只从标准输入包含当前头。保留原工作目录及 MinGW 的 DLL 搜索路径。"""
    command = syntax_command(entry)
    env = os.environ.copy()
    compiler = Path(command[0])
    if compiler.is_absolute():
        env["PATH"] = str(compiler.parent) + os.pathsep + env.get("PATH", "")
    source = f'#include "{header.as_posix()}"\n'
    result = subprocess.run(command, cwd=entry["directory"], env=env,
                            input=source.encode("utf-8"), stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    if result.returncode:
        diagnostics = result.stdout.decode("utf-8", errors="replace")
        print(f"{header.relative_to(ROOT)}:\n{diagnostics}", file=sys.stderr)
    return result.returncode == 0


def main() -> int:
    """优先沿用同名 .cc 的配置，独立头使用具有完整 SDL、ImGui 和 bgfx 路径的桌面配置。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build", help="CMake 构建目录")
    parser.add_argument("-j", "--jobs", type=int, default=4, help="同时运行的编译器数量")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")

    database = args.build_dir / "compile_commands.json"
    if not database.is_file():
        parser.error(f"Missing {database}. Configure CMake with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON.")
    entries = {(Path(item["directory"]) / item["file"]).resolve(): item
               for item in json.loads(database.read_text(encoding="utf-8-sig"))}
    desktop = entries.get(ROOT / "src/pipeline/render.cc")
    if not desktop:
        parser.error("Missing src/pipeline/render.cc. Reconfigure with -DANYDIVA_DESKTOP=ON.")

    headers = sorted(path for folder in ("src", "tests")
                     for path in (ROOT / folder).rglob("*.h") if path.is_file())
    if not headers:
        parser.error("No .h files found in src/ or tests/.")
    configs = (entries.get(header.with_suffix(".cc"), desktop) for header in headers)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        passed = sum(pool.map(check, headers, configs))
    print(f"Header syntax checks passed: {passed}/{len(headers)}")
    return int(passed != len(headers))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, StopIteration) as error:
        sys.exit(f"check_headers: {error}")
