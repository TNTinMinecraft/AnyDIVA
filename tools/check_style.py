"""检查项目自有 C++ 源码的扩展名、头文件保护宏和 clang-format 格式。"""

import argparse
from pathlib import Path
import re
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]


def expected_guard(relative: Path) -> str:
    """从项目相对路径生成保护宏，保留 src 或 tests 前缀以区分同名文件。"""
    stem = re.sub(r"[^A-Za-z0-9]", "_", relative.as_posix())
    return f"ANYDIVA_{stem.upper()}_"


def has_guard(path: Path, guard: str) -> bool:
    """检查首尾指令，允许开头的行注释和空行。若标注了结束宏名，也要与开头一致。"""
    lines = [line.strip() for line in path.read_text(encoding="utf-8-sig").splitlines()
             if line.strip() and not line.lstrip().startswith("//")]
    return (len(lines) >= 3 and lines[0] == f"#ifndef {guard}"
            and lines[1] == f"#define {guard}"
            and re.fullmatch(rf"#endif(?:\s*//\s*{guard})?", lines[-1]) is not None)


def main() -> int:
    """只遍历自有源码。写入模式仅修复排版，不重命名文件或改写保护宏。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="使用 clang-format 就地修复格式")
    parser.add_argument("--clang-format", default="clang-format", help="指定 clang-format 可执行文件")
    args = parser.parse_args()
    files = []
    failed = False
    for directory in ("src", "tests"):
        for path in sorted((ROOT / directory).rglob("*")):
            if not path.is_file():
                continue
            relative = path.relative_to(ROOT)
            suffix = path.suffix.lower()
            if suffix in (".cpp", ".hpp"):
                print(f"{relative}: legacy C++ extension", file=sys.stderr)
                failed = True
            if suffix not in (".cc", ".h"):
                continue
            files.append(path)
            if suffix == ".h":
                guard = expected_guard(relative)
                if not has_guard(path, guard):
                    print(f"{relative}: expected header guard {guard}", file=sys.stderr)
                    failed = True

    if not files:
        print("No .cc or .h files found in src/ or tests/.", file=sys.stderr)
        return 1

    # 分批传递绝对路径，避免在 Windows 上超过命令行上限，也不改变工具路径的解析目录。
    flags = ["-i"] if args.write else ["--dry-run", "--Werror"]
    batch = 64
    for start in range(0, len(files), batch):
        result = subprocess.run([args.clang_format, *flags, *files[start:start + batch]])
        if result.returncode:
            failed = True
    print(f"Checked {len(files)} C++ files.")
    return int(failed)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, UnicodeError) as error:
        sys.exit(f"check_style: {error}")
