"""分析同一次 v4l2-ctl 采集的 seq 与内核缓冲时间戳。"""
import argparse
import math
import re
from decimal import Decimal
from pathlib import Path

pattern = re.compile(r"cap dqbuf:.*?\bseq:\s*(\d+).*?\bts:\s*(\d+\.\d+)")

def summarize(lines):
    frames = []
    for line in lines:
        if "cap dqbuf:" not in line:
            continue
        match = pattern.search(line)
        if match is None:
            raise ValueError("存在无法识别的出队行，请先核对日志版本")
        frames.append((int(match[1]), Decimal(match[2])))
    if len(frames) < 2:
        raise ValueError("至少需要两条带序号和时间戳的出队记录")

    gaps = 0
    intervals = []
    for (prev_seq, prev_ts), (seq, ts) in zip(frames, frames[1:]):
        # sequence 为 u32，可自然回绕。重复、明显倒序提示会话有问题。
        step = (seq - prev_seq) % (1 << 32)
        if not 0 < step < (1 << 31) or ts <= prev_ts:
            raise ValueError("序号或时间戳异常，请按采集会话和时钟拆分")
        gaps += step - 1
        intervals.append((ts - prev_ts) * 1000)
    span = frames[-1][1] - frames[0][1]
    p95 = sorted(intervals)[math.ceil(len(intervals) * 0.95) - 1]
    return len(frames), gaps, (len(frames) - 1) / span, p95

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    try:
        with args.log.open(errors="replace") as lines:
            count, gaps, fps, p95 = summarize(lines)
    except (OSError, ValueError) as exc:
        parser.exit(1, str(exc) + "\n")
    print(f"观测帧={count} 序号缺口={gaps} 观测速率={fps:.3f} fps 间隔P95={p95:.3f} ms")
