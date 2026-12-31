#!/usr/bin/env python3
import json
import os
import re
import time
from nsh_session import Nsh
from run_safe_suite import clean_block

import argparse
ap = argparse.ArgumentParser()
ap.add_argument('--out', default='results/camera_concurrency')
args = ap.parse_args()
out = args.out
os.makedirs(out, exist_ok=True)
n = Nsh('COM5', logfile=os.path.join(out, 'serial_raw.log'))
summary = {}


def run(tag, cmd, timeout=60):
    print(f'[{tag}] {cmd}', flush=True)
    t0 = time.time()
    txt, completed = n.cmd(cmd, timeout=timeout)
    dt = time.time() - t0
    clean = clean_block(txt)
    with open(os.path.join(out, f'{tag}.log'), 'w', encoding='utf-8') as f:
        f.write(clean)
    summary[tag] = {'completed': completed, 'wall_s': round(dt, 2)}
    print(f'  completed={completed} wall={dt:.1f}s', flush=True)
    return clean


def get_cam_pid():
    ps = run('ps_with_camera_check', 'ps', 15)
    for ln in ps.splitlines():
        if 'camera 0' in ln and 'PID' not in ln:
            parts = ln.split()
            return int(parts[0])
    return None


def kill_pid(pid):
    if pid:
        print(f'killing camera pid={pid}', flush=True)
        run(f'kill_camera_{pid}', f'kill -9 {pid}', 10)


try:
    print('prompt:', n.wait_boot_prompt(30), flush=True)
    run('uname', 'uname -a', 10)
    run('solo_t10_before_cam', 'lcdbench -t 10', 30)

    # Start camera continuous stream (non-stop, non-save, no LCD writes)
    n.sync_prompt(timeout=10)
    n.ser.write(b'camera 0 &\r')
    n.ser.flush()
    time.sleep(2.0)
    cam_pid = get_cam_pid()
    print('camera pid:', cam_pid, flush=True)
    summary['camera_pid'] = cam_pid
    summary['camera_alive_at_start'] = cam_pid is not None
    if cam_pid is None:
        raise SystemExit('camera background task not running; abort camera test safely')

    # Concurrent LCD throughput while camera DMA runs
    run('cam_t20_lcdbench', 'lcdbench -t 20', 45)
    run('cam_s20_soak', 'lcdbench -s 20', 45)
    run('ps_during_cam_lcd_after', 'ps', 15)

    # Check camera still alive after ~40s of concurrent LCD load
    ps_after = run('ps_after_cam_lcd', 'ps', 15)
    cam_still_alive = any('camera 0' in ln and 'PID' not in ln for ln in ps_after.splitlines())
    summary['camera_still_alive_after_40s_lcd'] = cam_still_alive

    kill_pid(cam_pid)
    time.sleep(1.0)
    ps_clean = run('ps_after_kill_camera', 'ps', 15)
    summary['camera_gone_after_kill'] = not any('camera 0' in ln and 'PID' not in ln for ln in ps_clean.splitlines())

    run('solo_t10_after_cam', 'lcdbench -t 10', 30)

    json.dump(summary, open(os.path.join(out, 'summary.json'), 'w', encoding='utf-8'), ensure_ascii=False, indent=2)
    print('CAMERA CONCURRENCY QUANT DONE', flush=True)
finally:
    n.close()
