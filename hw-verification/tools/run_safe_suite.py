#!/usr/bin/env python3
"""Safe, recoverable HR + CPU% + contention suite (avoids NSH starvation)."""
import argparse
import json
import os
import time
from nsh_session import Nsh


def clean_block(text):
    lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    keep = [ln for ln in lines if ln.strip() != "nsh>" and not ln.rstrip().endswith("nsh>")]
    return "\n".join(keep).strip() + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM5")
    ap.add_argument("--out", required=True)
    ap.add_argument("--skip-reset", action="store_true")
    ap.add_argument("--no-smp", action="store_true", help="skip -a affinity tests (CPU1 binding hangs kernel)")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    n = Nsh(args.port, logfile=os.path.join(args.out, "serial_raw.log"))
    summary = {}

    def recover():
        try:
            n.ser.write(b"\x03")
            n.ser.flush()
            time.sleep(0.5)
            txt, done = n.cmd("echo alive", timeout=5)
            if done:
                return True
        except Exception:
            pass
        n.reset_board()
        return n.wait_boot_prompt(45)

    try:
        if not args.skip_reset:
            n.reset_board()
        ok = n.wait_boot_prompt(timeout=60)
        print("Boot prompt:", ok, flush=True)
        if not ok:
            raise SystemExit("No nsh prompt; aborting")

        def run(tag, cmd, timeout=40):
            print(f"[{tag}] {cmd}", flush=True)
            t0 = time.time()
            txt, completed = n.cmd(cmd, timeout=timeout)
            dt = time.time() - t0
            clean = clean_block(txt)
            with open(os.path.join(args.out, f"{tag}.log"), "w", encoding="utf-8") as f:
                f.write(clean)
            summary[tag] = {"command": cmd, "completed": completed, "wall_s": round(dt, 2)}
            print(f"  -> completed={completed}, wall={dt:.1f}s", flush=True)
            if not completed:
                print("  !! recovering board...", flush=True)
                rec = recover()
                summary[tag]["recovered"] = rec
                print("  -> recovered:", rec, flush=True)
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

        run("uname", "uname -a", 20)
        run("loadgen_solo_cpu", "loadgen -m 0 -t 8 -d 100", 25)
        run("lcdbench_r30", "lcdbench -r 30", 60)
        run("lcdbench_t15", "lcdbench -t 15", 35)

        # Background soak + CPU% sampling
        n.sync_prompt(timeout=10)
        bg_start("lcdbench -s 24")
        time.sleep(4.0)
        for i in range(3):
            run(f"ps_soak_{i+1}", "ps", 15)
            time.sleep(4.5)
        soak_tail = collect_until("lcdbench: done", timeout=15, tag="lcdbench_s24_bg_result")
        summary["lcdbench_s24_bg_done"] = "lcdbench: done" in soak_tail

        # CPU contention 100% duty at default priority (RR)
        bg_start("loadgen -m 0 -t 18 -d 100")
        time.sleep(1.0)
        run("cpu100_lcdbench_t15", "lcdbench -t 15", 40)
        collect_until("工作单元", timeout=12, tag="cpu100_loadgen_result")

        # CPU contention 50% duty at default priority (sleeps half time)
        bg_start("loadgen -m 0 -t 18 -d 50")
        time.sleep(1.0)
        run("cpu50_lcdbench_t15", "lcdbench -t 15", 40)
        collect_until("工作单元", timeout=12, tag="cpu50_loadgen_result")

        if not args.no_smp:
            # SMP affinity with safe 50% duty load on CPU1 (mask 2)
            bg_start("loadgen -m 0 -t 26 -d 50 -a 2")
            time.sleep(1.0)
            run("smp_lcd_cpu0_t10", "lcdbench -t 10 -a 1", 30)
            run("smp_lcd_free_t10", "lcdbench -t 10 -a 3", 30)
            collect_until("工作单元", timeout=10, tag="smp_loadgen_result")

        # PSRAM bandwidth competition
        bg_start("loadgen -m 1 -t 12 -d 100")
        time.sleep(1.0)
        run("bw_comp_lcdbench_t10", "lcdbench -t 10", 35)
        collect_until("工作单元", timeout=10, tag="bw_comp_loadgen_result")

        with open(os.path.join(args.out, "summary.json"), "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=2)
        print("SAFE SUITE DONE ->", args.out, flush=True)
    finally:
        n.close()


if __name__ == "__main__":
    main()
