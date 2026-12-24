#!/usr/bin/env python3
"""Async-specific benchmark, stats, lifetime stress and safe contention suite."""
import argparse
import json
import os
import time
from nsh_session import Nsh
from run_safe_suite import clean_block


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM5")
    ap.add_argument("--out", required=True)
    ap.add_argument("--skip-reset", action="store_true")
    ap.add_argument("--visual", action="store_true", help="run r60 at end to leave marker on screen")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    n = Nsh(args.port, logfile=os.path.join(args.out, "serial_raw.log"))
    summary = {}

    def run(tag, cmd, timeout=45):
        print(f"[{tag}] {cmd}", flush=True)
        t0 = time.time()
        txt, completed = n.cmd(cmd, timeout=timeout)
        dt = time.time() - t0
        clean = clean_block(txt)
        with open(os.path.join(args.out, f"{tag}.log"), "w", encoding="utf-8") as f:
            f.write(clean)
        summary[tag] = {"command": cmd, "completed": completed, "wall_s": round(dt, 2)}
        print(f"  -> completed={completed}, wall={dt:.1f}s", flush=True)
        return clean

    def bg_start(cmd):
        n.sync_prompt(timeout=10)
        n.ser.write((cmd + " &\r").encode())
        n.ser.flush()
        time.sleep(0.4)
        d = n.ser.read(n.ser.in_waiting)
        if d:
            n._record(d)

    def collect_until(marker, timeout=20, tag=None):
        t0 = time.time()
        out = bytearray()
        while time.time() - t0 < timeout:
            d = n.ser.read(n.ser.in_waiting or 1)
            if d:
                out.extend(d)
                n._record(d)
                dec = out.decode("utf-8", errors="ignore")
                if marker in dec:
                    time.sleep(0.6)
                    if n.ser.in_waiting:
                        d2 = n.ser.read(n.ser.in_waiting)
                        out.extend(d2)
                        n._record(d2)
                    break
            else:
                time.sleep(0.02)
        txt = out.decode("utf-8", errors="replace")
        if tag:
            with open(os.path.join(args.out, f"{tag}.log"), "w", encoding="utf-8") as f:
                f.write(txt)
        return txt

    try:
        if not args.skip_reset:
            n.reset_board()
        ok = n.wait_boot_prompt(timeout=60)
        print("Boot prompt:", ok, flush=True)
        if not ok:
            raise SystemExit("No nsh prompt")

        run("uname", "uname -a", 20)
        run("lcdbench_r30", "lcdbench -r 30", 60)
        run("lcdbench_t15", "lcdbench -t 15", 40)

        # Lifetime stress: back-to-back short runs with immediate exit/free
        stress_ok = True
        for i in range(5):
            r = run(f"lifetime_iter_{i+1}", "lcdbench -r 3", 30)
            if "lcdbench: done" not in r or summary[f"lifetime_iter_{i+1}"]["completed"] is False:
                stress_ok = False
        summary["lifetime_5x_pass"] = stress_ok
        alive, alive_done = n.cmd("echo STILL_ALIVE", timeout=10)
        summary["nsh_alive_after_lifetime"] = alive_done and "STILL_ALIVE" in alive
        print("NSH alive after 5x lifetime stress:", summary["nsh_alive_after_lifetime"], flush=True)

        # CPU% during async soak (background) - check hpwork CPU usage
        bg_start("lcdbench -s 20")
        time.sleep(4.0)
        run("ps_async_soak_1", "ps", 15)
        time.sleep(4.0)
        run("ps_async_soak_2", "ps", 15)
        soak_tail = collect_until("lcdbench: done", timeout=18, tag="lcdbench_s20_bg_result")
        summary["soak20_bg_done"] = "lcdbench: done" in soak_tail

        # Safe contention tests (worker on HPWORK priority 224 vs loadgen 100)
        bg_start("loadgen -m 0 -t 18 -d 100")
        time.sleep(1.0)
        run("cpu100_lcdbench_t15", "lcdbench -t 15", 40)
        collect_until("工作单元", timeout=12, tag="cpu100_loadgen_result")

        bg_start("loadgen -m 1 -t 12 -d 100")
        time.sleep(1.0)
        run("bw_comp_lcdbench_t10", "lcdbench -t 10", 35)
        collect_until("工作单元", timeout=10, tag="bw_comp_loadgen_result")

        if args.visual:
            run("visual_r60", "lcdbench -r 60", 40)

        with open(os.path.join(args.out, "summary.json"), "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=2)
        with open(os.path.join(args.out, "xfer_lines.txt"), "w", encoding="utf-8") as f:
            raw = open(os.path.join(args.out, "serial_raw.log"), "rb").read().decode("utf-8", errors="ignore")
            f.write("\n".join(ln for ln in raw.splitlines() if "xfer" in ln))
        print("ASYNC SUITE DONE ->", args.out, flush=True)
    finally:
        n.close()


if __name__ == "__main__":
    main()
