"""在 Windows 的独立目录中启动真实演出，核对首帧与音频时钟的顺序。"""
import argparse
import re
import shutil
import subprocess
import time
from pathlib import Path

import ctypes as ct
from ctypes import wintypes as wt

def close_player(pid):
    """向本测试进程的 SDL 演出窗口发送关闭请求。Windows 隐藏窗口没有 MainWindowHandle。"""
    user = ct.WinDLL("user32")
    callback = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    user.GetWindowThreadProcessId.argtypes = [wt.HWND, ct.POINTER(wt.DWORD)]
    user.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ct.c_int]
    user.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
    user.EnumWindows.argtypes = [callback, wt.LPARAM]

    @callback
    def visit(hwnd, _):
        owner = wt.DWORD()
        user.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        if owner.value == pid:
            kind = ct.create_unicode_buffer(128)
            user.GetClassNameW(hwnd, kind, 128)
            if kind.value == "SDL_app":
                user.PostMessageW(hwnd, 0x10, 0, 0)
        return True

    user.EnumWindows(visit, 0)


def check_log(log, process, seconds):
    """按事件顺序验证冻结时刻。超时只用于卡死检测，不作为载入成功依据。"""
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError("Player exited during launch")
        if log.exists():
            lines = log.read_text(encoding="utf8").splitlines()
            events = [(m[1], line) for line in lines
                      if (m := re.search(r"s (submitted|processed|primed|waiting_for_resources|ready|started|paused|failed|cancelled) ", line))]
            if events and events[-1][0] in ("started", "paused", "failed", "cancelled"):
                for event, line in events:
                    print(line)
                # 资源重试会清空上一轮预热，交接前必须有连续的完整提交。
                if [x[0] for x in events[-5:-1]] != ["submitted", "processed", "primed", "ready"]:
                    raise RuntimeError("Unexpected ordering of player events")
                if events[-1][0] not in ("started", "paused"):
                    raise RuntimeError("Playback failed")
                for _, line in events[:-2]:
                    pos = float(line.split("time=")[1])
                    if abs(pos - seconds) > .0001:
                        raise RuntimeError("Clock moved while preparing first frame")
                return
        time.sleep(.025)
    raise TimeoutError("Launch timed out")


def main():
    """副本单独写日志和偏好，原始可执行目录保持不变。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--rom", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--pv", type=int, default=637)
    parser.add_argument("--start", type=float, default=43.4166667)
    parser.add_argument("--style", choices=("ft", "mm"), default="ft")
    parser.add_argument("--backend", default="d3d11")
    parser.add_argument("--mode", choices=("play", "rhythm", "practice"), default="play")
    parser.add_argument("--difficulty", default="hard")
    parser.add_argument("--menu", choices=("rom", "imgui"), default="rom")
    parser.add_argument("--expected-preroll", type=float, default=0.)
    parser.add_argument("--cpu-aet", action="store_true")
    args = parser.parse_args()
    folder = args.output.resolve()
    folder.mkdir(parents=True, exist_ok=False)
    exe = shutil.copy2(args.exe, folder / "AnyDIVA.exe")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    command = [exe, "--rom", args.rom.resolve(), "--" + args.mode, "--mute", "--clean",
               "--pv", str(args.pv), "--style", args.style, "--backend", args.backend,
               "--menu", args.menu]
    if args.cpu_aet:
        command.append("--cpu-aet")
    if args.mode == "play":
        command.extend(["--start", str(args.start)])
        expected = args.start
    else:
        command.extend(["--difficulty", args.difficulty])
        expected = -args.expected_preroll
    process = subprocess.Popen(command, cwd=folder, startupinfo=startup)
    try:
        check_log(folder / "AnyDIVA.log", process, expected)
    finally:
        if process.poll() is None:
            close_player(process.pid)
        process.wait(timeout=15)
    if process.returncode:
        raise RuntimeError(f"Unexpected player exit code {process.returncode}")


if __name__ == "__main__":
    main()
