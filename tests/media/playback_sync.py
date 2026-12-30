"""核对 --trace-sync 整曲记录的 SDL 出队游标与画面时间。软件时钟无法测量屏幕与扬声器之间的物理延迟。"""

import argparse
import csv
import json
import math
from bisect import bisect_left
from collections import Counter
from pathlib import Path
from statistics import median


CLOCKS = ("wall_s", "submit_s", "music_s", "draw_s", "dsc_s", "device_s", "submit_device_s")
FORMAT = ("duration_s", "rate_hz", "buffer_frames")
FIELDS = CLOCKS + FORMAT + ("frame", "M", "pose_ratio", "pose_steps")
STATUSES = {"presented", "skipped", "no_drawable", "timeout", "unsupported", "missing"}


def read_trace(path):
    rows = []
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream, strict=True)
        header = reader.fieldnames or []
        missing = set(FIELDS).difference(header)
        if missing or len(set(header)) != len(header):
            raise ValueError(f"重复的列名或缺列 {sorted(missing)}")
        if ("present_status" in header) != ("present_s" in header):
            raise ValueError("呈现状态和时间必须一起提供")
        fields = FIELDS + (("completed",) if "completed" in header else ())
        last_present = 0
        for raw in reader:
            if None in raw or None in raw.values():
                raise ValueError(f"第 {reader.line_num} 行的列数错误")
            row = {key: float(raw[key]) for key in fields}
            i = len(rows)
            if row["frame"] != i or not all(map(math.isfinite, row.values())):
                raise ValueError(f"第 {reader.line_num} 行帧号不连续或含非有限值")
            if rows:
                if any(row[key] != rows[0][key] for key in FORMAT):
                    raise ValueError(f"帧 {i} 的音轨长度或设备参数改变")
                for key in CLOCKS:
                    if row[key] < rows[-1][key]:
                        raise ValueError(f"帧 {i} 的 {key} 倒退")
            for sample, submit in (("wall_s", "submit_s"), ("device_s", "submit_device_s")):
                previous = rows[-1][submit] if rows else 0
                if not previous <= row[sample] <= row[submit]:
                    raise ValueError(f"帧 {i} 的 {sample} 采样与提交顺序错误")
            if "present_status" in raw:
                status = row["present_status"] = raw["present_status"]
                if status not in STATUSES or bool(raw["present_s"]) != (status == "presented"):
                    raise ValueError(f"帧 {i} 的呈现状态或时间缺失或不匹配")
                if status == "presented":
                    t = row["present_s"] = float(raw["present_s"])
                    if not math.isfinite(t) or t < max(last_present, row["wall_s"]):
                        raise ValueError(f"帧 {i} 的呈现时间无效或倒退")
                    last_present = t
            rows.append(row)

    if len(rows) < 2:
        raise ValueError("缺少连续播放记录")
    first, last = rows[0], rows[-1]
    if any(first[k] <= 0 for k in FORMAT) or any(
        not first[k].is_integer() for k in ("rate_hz", "buffer_frames")
    ):
        raise ValueError("无效的时长、采样率或块大小")
    if "completed" in first and (last["completed"] != 1 or any(r["completed"] for r in rows[:-1])):
        raise ValueError("缺少唯一的自然结束标记")
    # 出队以整块更新。自然结束检查早于下一次绘制，容许在末帧提交或等帧时播完。
    # PV_END 到淡出结束期间角色可冻结，仅用绘制入参和设备时钟核对尾部。
    margin = 1 / 60 + first["buffer_frames"] / first["rate_hz"]
    end_margin = margin + last["submit_s"] - last["wall_s"]
    if "completed" in last and len(rows) > 2:
        end_margin += last["wall_s"] - rows[-2]["wall_s"]
    for key in ("music_s", "draw_s", "device_s"):
        if not 0 <= first[key] <= margin or last[key] <= first[key]:
            raise ValueError(f"{key} 未从曲首开始或没有推进")
        if key != "music_s" and abs(last[key] - first["duration_s"]) > end_margin:
            raise ValueError(f"{key} 与曲末不符，最后记录为 {last[key]:.6f} 秒")
    if first["wall_s"] != 0 or last["wall_s"] <= 0:
        raise ValueError("无效的实播时长")
    return rows


def stats(values):
    """单位毫秒。P95 和 P99 采用最近秩，保留原始差的符号。"""
    ordered = sorted(values)
    if not ordered:
        return None
    return dict(min=ordered[0], p50=median(ordered), max=ordered[-1],
                p95=ordered[math.ceil(.95 * len(ordered)) - 1],
                p99=ordered[math.ceil(.99 * len(ordered)) - 1])


def intervals(rows, clock):
    if len(rows) < 2:
        return None
    gaps = [(b[clock] - a[clock]) * 1000 for a, b in zip(rows, rows[1:])]
    end = rows[gaps.index(max(gaps)) + 1]
    return dict(**stats(gaps), longest_at_frame=int(end["frame"]), longest_at_s=end["draw_s"],
                over_25_ms=sum(g > 25 for g in gaps),
                over_2_ticks=sum(g > 2000 / 60 for g in gaps),
                over_3_ticks=sum(g > 3000 / 60 for g in gaps))


def offsets(pairs, end, window):
    """正值表示前者领先。只有首尾窗口都有观测值时才估计漂移。"""
    if not pairs:
        return None
    delta = [d for _, d in pairs]
    head = [d for t, d in pairs if t <= window]
    tail = [d for t, d in pairs if t >= end - window]
    h = median(head) if head else None
    t = median(tail) if tail else None
    absolute = stats(map(abs, delta))
    return dict(**stats(delta), abs_p95=absolute["p95"], abs_max=absolute["max"],
                head_median=h, tail_median=t, drift=t - h if head and tail else None)


def presentation(rows, window):
    # 读入时已检查时刻单调。同一时刻保留最后一次观测，避免除零。
    queue = {}
    for r in rows:
        queue[r["wall_s"]] = r["device_s"]
        queue[r["submit_s"]] = r["submit_device_s"]
    times = list(queue)
    shown = [r for r in rows if "present_s" in r]
    estimates = []
    for r in shown:
        t = r["present_s"]
        if not times[0] <= t <= times[-1]:
            continue
        if t in queue:
            device = queue[t]
        else:
            i = bisect_left(times, t)
            a, b = times[i - 1], times[i]
            device = queue[a] + (queue[b] - queue[a]) * (t - a) / (b - a)
        estimates.append((t, (r["draw_s"] - device) * 1000))
    latency = [(r["present_s"] - r["wall_s"]) * 1000 for r in shown]
    return {
        "statuses": Counter(r["present_status"] for r in rows),
        "presented_frames": len(shown),
        "sample_to_present_ms": stats(latency),
        "presented_under_30ms": sum(t < 30 for t in latency),
        "present_intervals_ms": intervals(shown, "present_s"),
        "estimate": "仅在 SDL 出队观测之间线性插值。整块出队会引入量化误差，块时长见 block_ms。",
        "estimated_frames": len(estimates),
        "estimated_abs_under_30ms": sum(abs(d) < 30 for _, d in estimates),
        "outside_device_range": len(shown) - len(estimates),
        "draw_minus_estimated_device_ms": offsets(estimates, rows[-1]["wall_s"], window),
    }


def summarize(rows):
    first, last = rows[0], rows[-1]
    window = min(5., last["wall_s"] / 2)

    def difference(a, b):
        pairs = [(r["wall_s"], (r[a] - r[b]) * 1000) for r in rows]
        return offsets(pairs, last["wall_s"], window)

    report = {
        "scope": __doc__,
        "completion": "natural" if "completed" in last else "inferred",
        "frames": len(rows),
        "duration_s": first["duration_s"],
        "rate_hz": int(first["rate_hz"]),
        "buffer_frames": int(first["buffer_frames"]),
        "block_ms": 1000 * first["buffer_frames"] / first["rate_hz"],
        "first": {key: first[key] for key in CLOCKS},
        "last": {key: last[key] for key in CLOCKS},
        "last_minus_duration_ms": {k: (last[k] - last["duration_s"]) * 1000
                                   for k in ("music_s", "draw_s", "device_s", "submit_device_s")},
        "average_fps": (len(rows) - 1) / last["wall_s"],
        "repeated_draws": sum(a["draw_s"] == b["draw_s"] for a, b in zip(rows, rows[1:])),
        "sample_intervals_ms": intervals(rows, "wall_s"),
        "submit_intervals_ms": intervals(rows, "submit_s"),
        "sample_to_submit_ms": stats((r["submit_s"] - r["wall_s"]) * 1000 for r in rows),
        "drift_window_s": window,
        "draw_minus_device_ms": difference("draw_s", "device_s"),
        "draw_minus_submit_device_ms": difference("draw_s", "submit_device_s"),
        "actor_minus_device_ms": difference("music_s", "device_s"),
        "actor_minus_submit_device_ms": difference("music_s", "submit_device_s"),
        "actor_minus_draw_ms": difference("music_s", "draw_s"),
        "device_minus_wall_ms": difference("device_s", "wall_s"),
    }
    if "present_status" in first:
        report["presentation"] = presentation(rows, window)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("--json", type=Path, help="另存 JSON 报告")
    args = parser.parse_args()
    try:
        report = json.dumps(summarize(read_trace(args.csv)), ensure_ascii=False,
                            allow_nan=False, indent=2)
        if args.json:
            if args.json.exists() and args.csv.samefile(args.json):
                parser.error("报告不能覆盖原始 CSV")
            args.json.write_text(report + "\n", encoding="utf-8")
        print(report)
    except (csv.Error, ValueError, OSError, OverflowError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
