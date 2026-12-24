#!/usr/bin/env python3
"""Run the common LCD benchmark + load contention suite over NSH on COM5."""
import argparse
import json
import os
import re
import time
from nsh_session import Nsh


def clean_block(text):
    # Keep lines, strip trailing shell prompt and blank noise
    lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    keep = [ln for ln in lines if ln.strip() != "nsh>" and not ln.rstrip().endswith("nsh>")]
    return "\n".join(keep).strip() + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM5")
    ap.add_argument("--out", required=True)
    ap.add_argument("--skip-reset", action="store_true")
    ap.add_argument("--skip-soak", action="store_true")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    n = Nsh(args.port, logfile=os.path.join(args.out, "serial_raw.log"))
    summary = {}
    try:
        if not args.skip_reset:
            n.reset_board()
        ok = n.wait_boot_prompt(timeout=90)
        print("Boot prompt:", ok, flush=True)
        if not ok:
            with open(os.path.join(args.out, "boot_timeout_window.txt"), "wb") as f:
                f.write(bytes(n.buf[-8000:]))
            raise SystemExit("No nsh prompt; aborting suite")

        def run(tag, cmd, timeout=180):
            print(f"[{tag}] {cmd}", flush=True)
            t0 = time.time()
            txt, completed = n.cmd(cmd, timeout=timeout)
            dt = time.time() - t0
            clean = clean_block(txt)
            with open(os.path.join(args.out, f"{tag}.log"), "w", encoding="utf-8") as f:
                f.write(clean)
            print(f"  -> completed={completed}, wall={dt:.1f}s, {len(clean)} chars", flush=True)
            summary[tag] = {"command": cmd, "completed": completed, "wall_s": round(dt, 2)}
            return clean

        def bg_start(tag, cmd):
            print(f"[{tag} bg] {cmd} &", flush=True)
            n.sync_prompt(timeout=10)
            n.ser.write((cmd + " &\r").encode())
            n.ser.flush()
            time.sleep(0.5)
            d = n.ser.read(n.ser.in_waiting)
            if d:
                n._record(d)

        def bg_wait_loadgen(tag, timeout=25):
            t0 = time.time()
            out = bytearray()
            while time.time() - t0 < timeout:
                d = n.ser.read(n.ser.in_waiting or 1)
                if d:
                    out.extend(d)
                    n._record(d)
                    dec = out.decode("utf-8", errors="ignore")
                    if "结束" in dec and "工作单元" in dec:
                        time.sleep(0.8)
                        if n.ser.in_waiting:
                            d2 = n.ser.read(n.ser.in_waiting)
                            out.extend(d2)
                            n._record(d2)
                        break
                else:
                    time.sleep(0.02)
            txt = out.decode("utf-8", errors="replace")
            with open(os.path.join(args.out, f"{tag}.log"), "w", encoding="utf-8") as f:
                f.write(txt)
            return txt

        run("uname", "uname -a", 30)
        run("dev", "ls /dev", 30)
        run("ps", "ps", 30)

        # Solo loadgen reference (CPU compute units in fixed time window)
        solo = run("loadgen_solo_cpu", "loadgen -m 0 -t 8 -d 100", 30)

        # Standard 5-pattern benchmark and throughput
        run("lcdbench_r30", "lcdbench -r 30", 180)
        run("lcdbench_t15", "lcdbench -t 15", 90)

        if not args.skip_soak:
            run("lcdbench_s20", "lcdbench -s 20", 60)

        # CPU competition: fixed loadgen compute task vs lcdbench throughput
        bg_start("cpu_comp_loadgen", "loadgen -m 0 -t 20 -d 100")
        time.sleep(1.0)
        run("cpu_comp_lcdbench_t15", "lcdbench -t 15", 60)
        comp_txt = bg_wait_loadgen("cpu_comp_loadgen_result", timeout=15)
        print("  loadgen competition tail:", comp_txt[-300:], flush=True)

        # PSRAM bandwidth competition (10s throughput)
        bg_start("bw_comp_loadgen", "loadgen -m 1 -t 14 -d 100")
        time.sleep(1.0)
        run("bw_comp_lcdbench_t10", "lcdbench -t 10", 60)
        bw_txt = bg_wait_loadgen("bw_comp_loadgen_result", timeout=12)
        print("  bw loadgen tail:", bw_txt[-200:], flush=True)

        with open(os.path.join(args.out, "summary.json"), "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=2)
        print("SUITE DONE ->", args.out, flush=True)
    finally:
        n.close()


if __name__ == "__main__":
    main()
