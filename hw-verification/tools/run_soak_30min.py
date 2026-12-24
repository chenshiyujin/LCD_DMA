#!/usr/bin/env python3
"""30-minute continuous LCD soak (docs/03 criterion 5) with live progress JSON."""
import argparse
import json
import os
import re
import time
from nsh_session import Nsh
from run_safe_suite import clean_block


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', default='COM5')
    ap.add_argument('--out', default='results/soak_30min')
    ap.add_argument('--seconds', type=int, default=1800)
    args = ap.parse_args()

    out = args.out
    os.makedirs(out, exist_ok=True)
    n = Nsh(args.port, logfile=os.path.join(out, 'serial_raw.log'))
    ts = int(time.time() * 1000)
    # Quoted marker trick: command echo contains "_\"DONE\"__", real shell output contains "_DONE__"
    plain_marker = f'__SOAK_DONE_{ts}_DONE__'
    shell_echo = f'__SOAK_DONE_{ts}_"DONE"__'
    timeout = args.seconds + 180

    result = {'started_at': time.strftime('%Y-%m-%d %H:%M:%S'), 'completed': False}

    try:
        ok = n.wait_boot_prompt(30)
        result['boot_prompt'] = ok
        n.cmd('uname -a', timeout=10)
        n.sync_prompt(timeout=10)
        t0 = time.time()
        n.ser.write(f'lcdbench -s {args.seconds}; echo {shell_echo}\r'.encode())
        n.ser.flush()

        outbuf = bytearray()
        last_status = 0
        done_at = None

        while time.time() - t0 < timeout:
            d = n.ser.read(n.ser.in_waiting or 1)
            if d:
                outbuf.extend(d)
                n._record(d)
            now = time.time()
            if done_at is None:
                dec_raw = bytes(outbuf)
                pos = dec_raw.rfind(plain_marker.encode())
                if pos != -1:
                    tail = bytes(dec_raw[pos + len(plain_marker):])
                    if tail.endswith(b'nsh>') or tail.endswith(b'nsh> ') or b'nsh>' in tail[-16:]:
                        done_at = now
            if done_at and now - done_at > 1.5:
                break
            if now - last_status >= 15:
                last_status = now
                dec = bytes(outbuf[-12000:]).decode('utf-8', errors='ignore').replace('\r', '\n')
                prog = [ln.strip() for ln in dec.splitlines() if '已刷' in ln or '失败' in ln or '压测结果' in ln]
                st = {
                    'elapsed_s': round(now - t0, 1),
                    'target_s': args.seconds,
                    'done': done_at is not None,
                    'bytes_rx': len(outbuf),
                    'recent_progress': prog[-3:],
                }
                with open(os.path.join(out, 'status.json'), 'w', encoding='utf-8') as f:
                    json.dump(st, f, ensure_ascii=False, indent=2)

        elapsed = time.time() - t0
        completed = marker_in_output = plain_marker in bytes(outbuf).decode('utf-8', errors='ignore') and done_at is not None
        if not completed and elapsed >= timeout - 1:
            # Only interrupt on genuine hard timeout
            n.ser.write(b'\x03')
            n.ser.flush()
            time.sleep(1.0)

        clean = clean_block(bytes(outbuf).decode('utf-8', errors='replace')).replace(plain_marker, '').strip() + '\n'
        with open(os.path.join(out, 'lcdbench_s_long.log'), 'w', encoding='utf-8') as f:
            f.write(clean)

        def grab(pat, cast=float):
            m = re.findall(pat, clean)
            return cast(m[-1]) if m else None

        result.update({
            'completed': bool(completed),
            'wall_s': round(elapsed, 2),
            'duration_s_reported': grab(r'总时长\s*:\s*([\d.]+)\s*秒'),
            'frames': grab(r'总帧数\s*:\s*(\d+)', int),
            'failures': grab(r'失败次数\s*:\s*(\d+)', int),
            'avg_frame_us': grab(r'平均帧耗时:\s*([\d.]+)'),
            'max_interval_us': grab(r'最长间隔\s*:\s*(\d+)', int),
            'bandwidth_mbs': grab(r'折算带宽\s*:\s*([\d.]+)\s*MB/s'),
        })
        json.dump(result, open(os.path.join(out, 'soak_summary.json'), 'w', encoding='utf-8'), ensure_ascii=False, indent=2)
        print('SOAK DONE:', json.dumps(result, ensure_ascii=False), flush=True)

        if completed:
            post, pdone = n.cmd('lcdbench -r 30', timeout=40)
            open(os.path.join(out, 'post_soak_r30.log'), 'w', encoding='utf-8').write(clean_block(post))
            print('POST SOAK r30 completed:', pdone, flush=True)
    finally:
        n.close()


if __name__ == '__main__':
    main()
