"""比较同一输入和采样周期下两批 audio_clock_probe 记录，输出毫秒统计。"""

import argparse
import csv
import math
from pathlib import Path


def read_run(path, hz):
    samples = []
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = csv.DictReader(stream, strict=True)
        if rows.fieldnames != ["frame", "wall", "queued", "player"]:
            raise ValueError(f"{path} 的表头与 audio_clock_probe 不符")
        for i, row in enumerate(rows):
            times = tuple(float(row[k]) for k in ("wall", "queued", "player"))
            if int(row["frame"]) != i or not all(map(math.isfinite, times)):
                raise ValueError(f"{path} 第 {i} 帧缺失或时间无效")
            if samples and any(t < prev for t, prev in zip(times, samples[-1])):
                raise ValueError(f"{path} 第 {i} 帧时钟倒退")
            samples.append(times)
    if len(samples) < 2:
        raise ValueError(f"{path} 缺少连续帧")
    # 单拍允许阻塞，整段时间仍应符合指定的目标频率。
    if abs(samples[-1][0] - (len(samples) - 1) / hz) > max(0.1, 2 / hz):
        raise ValueError(f"{path} 采样时长与 {hz} Hz 不符")
    return samples


def summarize(runs, hz):
    gaps = [[], [], []]
    for run in runs:
        for i, (wall, queued, player) in enumerate(run):
            for series, delta in zip(gaps, (player - queued, player - wall, wall - i / hz)):
                series.append(abs(delta) * 1000)
    index = math.ceil(0.95 * len(gaps[0])) - 1
    return [sorted(series)[index] for series in gaps]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hz", type=int, required=True, choices=range(1, 361), metavar="HZ")
    parser.add_argument("--before", type=Path, nargs="+", required=True)
    parser.add_argument("--after", type=Path, nargs="+", required=True)
    args = parser.parse_args()
    try:
        before = [read_run(path, args.hz) for path in args.before]
        after = [read_run(path, args.hz) for path in args.after]
        if list(map(len, before)) != list(map(len, after)):
            raise ValueError("两版的轮数与每轮帧数应分别相同")
    except (OSError, csv.Error, TypeError, ValueError) as exc:
        parser.error(str(exc))
    print(f"{args.hz} Hz, {sum(map(len, before))} samples per build, P95 absolute error (ms)")
    print("build    player-queued  player-wall   wall-deadline")
    for label, runs in (("before", before), ("after", after)):
        print(f"{label:<7}", *(f"{x:13.4f}" for x in summarize(runs, args.hz)))


if __name__ == "__main__":
    main()
