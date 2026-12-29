"""将原版 run1 实测与同机原生发链逐记录对齐。只给探针发送时钟，不发送姿态或切场事件。

python tests/physics/runtime_compare.py build/bin/runtime_probe.exe ../Steam_DLC/rom \
    ../divamegamix/physics/runtime/run1 build-tmp/live

世界位置误差为毫米，速度和 dv 为毫米/单位积分步。固定步的末个实际状态可能早于或
晚于抓取时刻，快照也可能发生在中间的补步。snapshot 是演员末次更新标记，不能区分
哪根发束命中。两侧分别核对积分输入，汇总时按 record 去重统计事件。
"""

import argparse
import csv
import json
import math
from pathlib import Path
from statistics import fmean
import struct
import subprocess
import tempfile


FIELDS = ("p0", "v0", "dv", "final_p", "final_v")
METRICS = ("anchor_mm", "p0_mm", "v0_mm_step", "dv_mm_step", "p_mm", "v_mm_step",
           "max_p_mm", "max_p0_mm", "max_v0_mm_step", "tip_p0_mm", "tip_v0_mm_step",
           "tip_mm", "tip_relative_mm", "tip_v_mm_step")


def read_csv(path):
    """逐行读取带或不带 UTF-8 BOM 的抓取表，避免同时保留两份全曲节点。"""
    with path.open(encoding="utf-8-sig", newline="") as stream:
        yield from csv.DictReader(stream)


def write_csv(path, rows):
    """写出保留字段名的离线报告。"""
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)


def precise_times(capture, steps):
    """按记录号只取 2428BB 写入的 PV+2D348 纳秒时钟，逐项与另一路 DSC 单精度秒数核对。"""
    remaining = {int(step["record"]): step for step in steps}
    if len(remaining) != len(steps):
        raise ValueError("Duplicate step record")
    previous = -1
    path = capture / "frames.jsonl"
    with path.open(encoding="utf-8-sig") as stream:
        for line in stream:
            sample = json.loads(line)
            record = sample[0]
            if record not in remaining:
                continue
            step = remaining.pop(record)
            # capture.py::times 的第十项为 int64。秒数以可回读的精度写给探针，
            # 不从动画、骨姿态、快照标志或调试状态反求时间。
            ns = sample[4][9]
            if type(ns) is not int or ns <= previous:
                raise ValueError(f"Invalid script counter at record {record}")
            seconds = ns / 1_000_000_000
            rounded, = struct.unpack("<f", struct.pack("<f", seconds))
            if rounded != float(step["dsc_s"]) or rounded != sample[3]:
                raise ValueError(f"Inconsistent script clocks at record {record}")
            step["probe_s"] = seconds
            previous = ns
            if not remaining:
                return
    raise ValueError(f"Missing script counter for {len(remaining)} steps in {path}")


def run_probe(args, steps, schedule, output):
    """倍率 0 选择固定步；实时路径只传原始 M，禁止把拟合 h 作为输入。"""
    with schedule.open("w", encoding="ascii") as stream:
        for step in steps:
            ratio = float(step["M"])
            if not math.isfinite(ratio) or ratio <= 0:
                raise ValueError(f"Bad M at record {step['record']}")
            print(step["record"], step["probe_s"], 0 if args.fixed else ratio, file=stream)
    command = [args.probe.resolve(), args.rom, str(args.pv), args.chart, args.outfit,
               schedule, output]
    if args.raw_osage:
        command.append("--raw-osage")
    subprocess.run(command, check=True)


def vec(row, name):
    """原始节点和本地求解器均使用世界坐标，以米为长度单位。"""
    return (float(row[name + "_x"]), float(row[name + "_y"]), float(row[name + "_z"]))


def node_at(rows, record, side, number):
    """不按行号猜时间；校验两张表的记录、左右束和节点序号，防止漏行错位。"""
    row = next(rows, None)
    if (not row or row["record"] != record or row["side"] != side
            or row["node"] != str(number)):
        raise ValueError(f"Missing or misaligned row at record {record} {side}{number}")
    return row


def errors(actual, reference, anchor):
    """计算一条主链的平均、最大和末端误差，另列去挂点平移后的末端误差。"""
    totals = [0.] * len(FIELDS)
    peak = peak_input = peak_speed = 0.
    for local, original in zip(actual, reference):
        diff = [1000 * math.dist(vec(local, name), vec(original, name)) for name in FIELDS]
        if not all(map(math.isfinite, diff)):
            raise ValueError(f"Non-finite state at record {local['record']}")
        for i, value in enumerate(diff):
            totals[i] += value
        peak = max(peak, diff[3])
        peak_input = max(peak_input, diff[0])
        peak_speed = max(peak_speed, diff[1])

    root = vec(actual[0], "anchor")
    target = vec(anchor, "anchor")
    tip = vec(actual[-1], "final_p")
    expected = vec(reference[-1], "final_p")
    relative = math.dist([a - b for a, b in zip(tip, root)],
                         [a - b for a, b in zip(expected, target)])
    if not math.isfinite(relative):
        raise ValueError(f"Non-finite anchor at record {anchor['record']}")
    return dict(zip(METRICS, (1000 * math.dist(root, target),
                              *(value / len(actual) for value in totals),
                              peak, peak_input, peak_speed, diff[0], diff[1], diff[3],
                              1000 * relative, diff[4])))


def align(steps, capture, local):
    """两侧均须有 20 个节点；遇到显式缺样保留空值，不能将静止复用认作有效匹配。"""
    roots = read_csv(capture / "roots-live.csv")
    originals = read_csv(capture / "nodes-live.csv")
    native = read_csv(local)
    for step in steps:
        record = step["record"]
        first = next(native, None)
        if not first or first["record"] != record:
            raise ValueError(f"Missing probe step at record {record}")
        missing = first["tick"] == "-1"
        for side in "LR":
            root = next(roots, None)
            if not root or root["record"] != record or root["side"] != side:
                raise ValueError(f"Mismatched anchor at record {record}")
            ref = [node_at(originals, record, side, i) for i in range(1, 21)]
            expected = step["left_in" if side == "L" else "right_in"]
            if any(row["before_source"] != expected or row["key"] != step["key"] for row in ref):
                raise ValueError(f"Inconsistent original event at record {record}")
            metrics = dict.fromkeys(METRICS, "")
            if not missing:
                if side == "L" and (first["node"] != "1" or first["side"] != "L"):
                    raise ValueError(f"Missing L1 at record {record}")
                actual = [first] if side == "L" else []
                actual.extend(node_at(native, record, side, i) for i in range(len(actual) + 1, 21))
                metrics = errors(actual, ref, root)
            yield dict(record=record, dsc_s=step["dsc_s"], frame=60 * float(step["dsc_s"]),
                       probe_s=step["probe_s"],
                       side=side, M=step["M"], ref_h=step["h_slot4"], key=step["key"],
                       ref_snapshot=int(expected == "snapshot"), tick=first["tick"],
                       snapshot=first["snapshot"] if not missing else "", **metrics)
    if any(next(table, None) is not None for table in (roots, originals, native)):
        raise ValueError("Unmatched trailing records")


def summarize(name, rows):
    """各束等长，等权平均等价于对所有有效自由点逐点平均。"""
    valid = [row for row in rows if row["tick"] != "-1"]
    if not valid:
        raise ValueError(f"No valid records in {name}")
    expected = {row["record"] for row in rows if row["ref_snapshot"]}
    observed = {row["record"] for row in valid if row["snapshot"] == "1"}
    result = dict(group=name, chains=len(valid), missing=len(rows) - len(valid),
                  expected=len(expected), matched=len(expected & observed),
                  unexpected=len(observed - expected))
    result.update({metric: fmean(row[metric] for row in valid) for metric in METRICS})
    for key in ("p_mm", "tip_mm"):
        result["p95_" + key] = sorted(row[key] for row in valid)[math.ceil(.95 * len(valid)) - 1]
    result["peak_anchor_mm"] = max(row["anchor_mm"] for row in valid)
    result["peak_node_mm"] = max(row["max_p_mm"] for row in valid)
    print(f"{name:16s} chains={len(valid):5d} anchor={result['anchor_mm']:7.3f} "
          f"p0={result['p0_mm']:8.3f} v0={result['v0_mm_step']:7.3f} "
          f"p={result['p_mm']:8.3f} tip={result['tip_mm']:8.3f} "
          f"snap={result['matched']}/{result['expected']} extra={result['unexpected']}")
    return result


def verify_run1(rows, groups):
    """原始首遍轨迹的回归上限。全程均值和 P95 分开验收，避免短时跳变被静态段稀释。"""
    overall = groups[0]
    if (overall["chains"] != 7923 * 2 or overall["missing"]
            or overall["matched"] != 54 or overall["expected"] != 54
            or overall["unexpected"]):
        raise ValueError("Expected 7923 live steps and exactly 54 snapshot pairs")
    if any(r["ref_snapshot"] != int(r["key"] != "") for r in rows):
        raise ValueError("Inconsistent original snapshot keys")

    def check(name, value, limit):
        if not math.isfinite(value) or value > limit:
            raise ValueError(f"{name}: {value:.5f} exceeds {limit}")

    # 留出单精度矩阵和接触顺序引起的差异，同时捕获以绝对 DSC 秒数替代动作累加的回归。
    # 后者在长片段造成亚帧相位差，可能只有一小段擦过手臂的发梢明显偏离。
    for metric, limit in (("p_mm", .12), ("tip_mm", .25), ("p95_p_mm", .45),
                          ("p95_tip_mm", .9), ("v_mm_step", .05),
                          ("peak_anchor_mm", 1.), ("peak_node_mm", 25.)):
        check(metric, overall[metric], limit)
    cuts = next(g for g in groups if g["group"] == "snapshots")
    check("cut position", cuts["p0_mm"], .2)
    check("cut velocity", cuts["v0_mm_step"], .02)
    check("peak cut position", max(r["max_p0_mm"] for r in rows if r["ref_snapshot"]), 1.)
    check("peak cut speed", max(r["max_v0_mm_step"] for r in rows if r["ref_snapshot"]), .1)
    # 同时核对转身中途和大角度切镜的双侧末端。以记录编号确定目标，禁止挑选邻近好帧。
    for record, limit in (("3817", 3.), ("4494", .5)):
        pair = [r for r in rows if r["record"] == record]
        if len(pair) != 2:
            raise ValueError(f"Missing paired tips at record {record}")
        for row in pair:
            check(f"record {record} {row['side']} tip", row["tip_mm"], limit)


def report(args, rows):
    """给出全程、原版快照和目标时刻。最近帧必须报告实际时间，不对切换点插值。"""
    write_csv(args.output / "metrics.csv", rows)
    cuts = [row for row in rows if row["ref_snapshot"]]
    if cuts:
        write_csv(args.output / "cuts.csv", cuts)
    groups = [summarize("all", rows)]
    if cuts:
        groups.append(summarize("snapshots", cuts))
    if args.common_with:
        valid = {(r["record"], r["side"], r["dsc_s"]) for r in read_csv(args.common_with)
                 if r["tick"] != "-1"}
        common = [r for r in rows if (r["record"], r["side"], r["dsc_s"]) in valid]
        groups.append(summarize("common", common))
    for frame in args.frames:
        nearest = min(rows, key=lambda r: abs(r["frame"] - frame))
        sample = [r for r in rows if r["record"] == nearest["record"]]
        for row in sample:
            groups.append(summarize(f"{row['frame']:.4f} {row['side']}", [row]))
        groups.append(summarize(f"{frame:g} +/- 12", [r for r in rows if abs(r["frame"] - frame) <= 12]))
    write_csv(args.output / "summary.csv", groups)
    if args.verify:
        verify_run1(rows, groups)


def main():
    """只在显式指定 --keep-state 时保留大体积的本地逐节点表。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("rom", type=Path)
    parser.add_argument("capture", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--pv", type=int, default=272)
    parser.add_argument("--chart", default="HARD")
    parser.add_argument("--outfit", default="MIK:001")
    parser.add_argument("--frames", type=float, nargs="*", default=(5158, 6241))
    parser.add_argument("--fixed", action="store_true", help="使用生产固定步路径")
    parser.add_argument("--precise-time", action="store_true", help="使用 frames.jsonl 原始 DSC 纳秒时钟")
    parser.add_argument("--raw-osage", action="store_true", help="关闭本地发束补偿")
    parser.add_argument("--verify", action="store_true", help="验收原版 run1 完整轨迹和入口")
    parser.add_argument("--keep-state", action="store_true", help="保留原生逐节点表 native.csv")
    parser.add_argument("--common-with", type=Path, help="另算与指定 metrics.csv 均有数据的子集")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    steps = list(read_csv(args.capture / "steps.csv"))
    if not steps:
        raise ValueError("Empty original time schedule")
    if args.precise_time:
        precise_times(args.capture, steps)
    else:
        for step in steps:
            step["probe_s"] = step["dsc_s"]
    with tempfile.TemporaryDirectory(dir=args.output) as tmp:
        state = (args.output if args.keep_state else Path(tmp)) / "native.csv"
        run_probe(args, steps, Path(tmp) / "schedule.txt", state)
        report(args, list(align(steps, args.capture, state)))


if __name__ == "__main__":
    main()
