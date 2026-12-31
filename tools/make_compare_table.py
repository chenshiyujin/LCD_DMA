#!/usr/bin/env python3
"""把两次 lcdbench 输出（改造前 / 改造后）整理成一张 Markdown 对比表。

用法：
    python3 tools/make_compare_table.py 改造前.log 改造后.log
    python3 tools/make_compare_table.py 改造前.log 改造后.log --out 对比表.md

输入是串口抓下来的 lcdbench 原始输出，本工具只做识别与排版，不改动任何数值。
识别不到的字段会显式标成“未采集”，不会补默认值。

AI-assisted: 对齐日志格式与比较判据。
"""

import argparse
import os
import re
import sys

#  纯红        平均    1234.5 us  中位     1200  P95     1500  最小     1100  最大     2000  带宽   0.09 MB/s
PAT_ROW = re.compile(
    r"^\s*(?P<name>\S+)\s+平均\s+(?P<avg>\d+(?:\.\d+)?)\s*us"
    r".*?中位\s+(?P<p50>\d+)"
    r".*?P95\s+(?P<p95>\d+)"
    r".*?最小\s+(?P<min>\d+)"
    r".*?最大\s+(?P<max>\d+)"
    r".*?带宽\s+(?P<mbps>\d+(?:\.\d+)?)\s*MB/s"
)

PAT_SOAK = {
    "总帧数": re.compile(r"总帧数\s*:\s*(\d+)"),
    "失败次数": re.compile(r"失败次数\s*:\s*(\d+)"),
    "平均帧耗时": re.compile(r"平均帧耗时\s*:\s*(\d+(?:\.\d+)?)"),
    "最长间隔": re.compile(r"最长间隔\s*:\s*(\d+)"),
    "折算带宽": re.compile(r"折算带宽\s*:\s*(\d+(?:\.\d+)?)"),
}

PAT_THROUGHPUT = {
    "模式": r"模式\s+(sync|async)",
    "成功": r"吞吐结果[：:]\s*成功\s*(\d+)",
    "失败": r"吞吐结果[：:].*?失败\s*(\d+)",
    "帧率 (fps)": r"实际帧率\s*([\d.]+)\s*fps",
    "带宽 (MB/s)": r"实际帧率.*?带宽\s*([\d.]+)\s*MB/s",
    "平均填充 (us)": r"平均填充\s*([\d.]+)\s*us",
    "平均提交 (us)": r"平均提交\s*([\d.]+)\s*us",
    "最大提交 (us)": r"最大提交\s*(\d+)\s*us",
}

PAT_HEADER = re.compile(r"分辨率\s+(\d+)x(\d+)\s+色深\s+(\d+)\s*bpp\s+一帧\s+(\d+)\s*字节")


def parse_log(path):
    rows = {}
    soak = {}
    throughput = {}
    header = None

    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            if header is None:
                m = PAT_HEADER.search(line)
                if m:
                    header = {"xres": m.group(1), "yres": m.group(2),
                              "bpp": m.group(3), "frame_bytes": m.group(4)}
            m = PAT_ROW.match(line)
            if m:
                rows[m.group("name")] = {
                    "avg": float(m.group("avg")),
                    "p50": int(m.group("p50")),
                    "p95": int(m.group("p95")),
                    "min": int(m.group("min")),
                    "max": int(m.group("max")),
                    "mbps": float(m.group("mbps")),
                }
                continue
            for key, pat in PAT_SOAK.items():
                m = pat.search(line)
                if m:
                    soak[key] = m.group(1)
            for key, pat in PAT_THROUGHPUT.items():
                m = re.search(pat, line)
                if m:
                    throughput[key] = m.group(1)
    return header, rows, soak, throughput


def delta(before, after, higher_is_better):
    """给出变化百分比与方向判断；任一侧缺失返回 (—, —)。"""
    if before is None or after is None or before == 0:
        return "—", ""
    pct = (after - before) * 100.0 / before
    better = pct > 0 if higher_is_better else pct < 0
    arrow = "↓" if pct < 0 else ("↑" if pct > 0 else "→")
    verdict = "持平" if abs(pct) <= 0.5 else ("改善" if better else "变差")
    return "%+.1f%% %s" % (pct, arrow), verdict


def main():
    ap = argparse.ArgumentParser(description="生成 lcdbench 改造前后对比表")
    ap.add_argument("before", help="改造前日志")
    ap.add_argument("after", help="改造后日志")
    ap.add_argument("--out", help="输出 Markdown 文件（不填则打印）")
    ap.add_argument("--label-before", default="改造前")
    ap.add_argument("--label-after", default="改造后")
    args = ap.parse_args()

    for p in (args.before, args.after):
        if not os.path.isfile(p):
            print("找不到日志：%s" % p, file=sys.stderr)
            return 2

    hb, rb, sb, tb = parse_log(args.before)
    ha, ra, sa, ta = parse_log(args.after)

    if not hb or not ha or hb != ha:
        print("缺少设备信息或两份日志的分辨率、色深、帧长不一致。", file=sys.stderr)
        return 2
    if not ((rb.keys() & ra.keys()) or (sb.keys() & sa.keys())
            or ("帧率 (fps)" in tb and "帧率 (fps)" in ta)):
        print("没有可比的常规、压测或吞吐结果。请使用相同模式的完整日志。", file=sys.stderr)
        return 2

    lines = ["## 改造前后对比表", "",
             "两次均为 {xres}×{yres}，{bpp} bpp，每帧 {frame_bytes} 字节。".format(**hb), ""]
    if rb and ra:
        names = [n for n in rb if n in ra]
        lines.append("### 常规模式（每类图案各报平均/中位/P95）")
        lines.append("")
        lines.append("| 图案 | 指标 | %s | %s | 变化 | 判定 |"
                     % (args.label_before, args.label_after))
        lines.append("|---|---|---|---|---|---|")
        for n in names:
            for key, label, hib in (("avg", "平均耗时(us)", False),
                                    ("p50", "中位耗时(us)", False),
                                    ("p95", "P95(us)", False),
                                    ("mbps", "带宽(MB/s)", True)):
                b = rb[n].get(key)
                a = ra[n].get(key)
                d, v = delta(b, a, hib)
                lines.append("| %s | %s | %s | %s | %s | %s |"
                             % (n, label, "-" if b is None else b,
                                "-" if a is None else a, d, v))
        lines.append("")

    if sb or sa:
        lines.append("### 压测模式")
        lines.append("")
        lines.append("| 指标 | %s | %s |" % (args.label_before, args.label_after))
        lines.append("|---|---|---|")
        for key in ("总帧数", "失败次数", "平均帧耗时", "最长间隔", "折算带宽"):
            lines.append("| %s | %s | %s |"
                         % (key, sb.get(key, "未采集"), sa.get(key, "未采集")))
        lines.append("")

    if tb or ta:
        lines += ["### 吞吐模式", "",
                  "| 指标 | %s | %s |" % (args.label_before, args.label_after),
                  "|---|---|---|"]
        for key in PAT_THROUGHPUT:
            lines.append("| %s | %s | %s |" %
                         (key, tb.get(key, "未采集"), ta.get(key, "未采集")))
        lines += ["", "帧率包括等待最后一帧完成的时间。异步提交耗时只覆盖拷贝、等待空槽和入队。", ""]
    lines.append("### 条件与证据")
    lines.append("")
    lines.append("- 同一块板、同一分辨率、同一图案、同样的次数与压测秒数")
    lines.append("- 请记录两次使用的固件版本与提交号")
    lines.append("- 请留存三原色、棋盘格和方向标记的照片")
    lines.append("- 日志文件为 `%s`、`%s`" % (os.path.basename(args.before),
                                             os.path.basename(args.after)))
    text = "\n".join(lines) + "\n"

    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text)
        print("已写入 %s" % args.out)
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
