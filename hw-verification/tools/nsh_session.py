#!/usr/bin/env python3
"""Serial NSH test driver for ESP32-S3 USB Serial/JTAG (COM5)."""
import argparse
import os
import re
import time
import serial


class Nsh:
    def __init__(self, port="COM5", baud=115200, logfile=None):
        self.ser = serial.Serial(port, baud, timeout=0.1, write_timeout=5)
        self.ser.dtr = False
        self.ser.rts = False
        self.logfile = logfile
        self.buf = bytearray()
        if logfile:
            os.makedirs(os.path.dirname(os.path.abspath(logfile)), exist_ok=True)
            self._lf = open(logfile, "ab")
        else:
            self._lf = None

    def close(self):
        if self._lf:
            self._lf.close()
        self.ser.close()

    def _record(self, data):
        if self._lf:
            self._lf.write(data)
            self._lf.flush()

    def read_for(self, seconds, stop_when_quiet=None):
        end = time.time() + seconds
        quiet_since = None
        start_len = len(self.buf)
        out = bytearray()
        while time.time() < end:
            n = self.ser.in_waiting
            if n:
                data = self.ser.read(n)
                out.extend(data)
                self._record(data)
                quiet_since = None
            else:
                if quiet_since is None:
                    quiet_since = time.time()
                elif stop_when_quiet and time.time() - quiet_since >= stop_when_quiet:
                    break
                time.sleep(0.02)
        return bytes(out)

    def reset_board(self):
        self.ser.rts = True
        time.sleep(0.15)
        self.ser.rts = False

    def wait_boot_prompt(self, timeout=90):
        t0 = time.time()
        last_rx = time.time()
        last_tx = time.time()
        window = bytearray()
        while time.time() - t0 < timeout:
            try:
                n = self.ser.in_waiting
                if n:
                    d = self.ser.read(n)
                    self._record(d)
                    last_rx = time.time()
                    window.extend(d)
                    if len(window) > 8192:
                        del window[:4096]
                    if b"nsh>" in window[-64:]:
                        time.sleep(0.8)
                        if self.ser.in_waiting:
                            d2 = self.ser.read(self.ser.in_waiting)
                            self._record(d2)
                        return True
                elif time.time() - last_rx > 1.5 and time.time() - last_tx > 1.0:
                    # Elicit prompt if shell already idle or probe liveness
                    self.ser.write(b"\r")
                    self.ser.flush()
                    last_tx = time.time()
                    time.sleep(0.05)
            except serial.SerialException:
                time.sleep(0.2)
        return False

    def sync_prompt(self, timeout=10):
        self.ser.write(b"\r")
        self.ser.flush()
        t0 = time.time()
        buf = bytearray()
        while time.time() - t0 < timeout:
            d = self.ser.read(self.ser.in_waiting or 1)
            if d:
                buf.extend(d)
                self._record(d)
                if buf.endswith(b"nsh> ") or buf.endswith(b"nsh>"):
                    return True
        return False

    def cmd(self, command, timeout=60, quiet=0.4):
        self.sync_prompt(timeout=10)
        ts = f"{int(time.time() * 1000)}{id(self) % 1000}"
        marker = f"__LCD_DONE_{ts}__".encode()
        # Echoed command keeps quotes: __LCD_DONE_"123"__; shell output strips them.
        full = f'{command}; echo __LCD_DONE_"{ts}"__\r'
        self.ser.write(full.encode())
        self.ser.flush()
        t0 = time.time()
        out = bytearray()
        seen_marker = False
        last_data = time.time()
        while time.time() - t0 < timeout:
            d = self.ser.read(self.ser.in_waiting or 1)
            if d:
                out.extend(d)
                self._record(d)
                last_data = time.time()
                if marker in out:
                    seen_marker = True
                    marker_pos = out.rfind(marker)
                    tail = bytes(out[marker_pos + len(marker):])
                    if tail.endswith(b"nsh> ") or tail.endswith(b"nsh>"):
                        break
            else:
                if seen_marker and time.time() - last_data > quiet:
                    break
                time.sleep(0.02)
        else:
            self.ser.write(b"\x03")
            self.ser.flush()
            self.read_for(2.0)
        text = out.decode("utf-8", errors="replace")
        # Remove echoed command line (first line containing 'echo __LCD_DONE_')
        lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
        lines = [ln for ln in lines if "echo __LCD_DONE_" not in ln]
        text = "\n".join(lines)
        mstr = marker.decode()
        text = text.replace(mstr + "\n", "").replace(mstr, "")
        text = re.sub(r"\nnsh>\s*$", "", text)
        return text, (marker in out)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM5")
    ap.add_argument("--out", required=True, help="Output directory for serial logs")
    ap.add_argument("--reset", action="store_true", help="Hardware reset before session")
    ap.add_argument("--cmd", action="append", default=[], help="Command to run (repeatable)")
    ap.add_argument("--timeout", type=int, default=120)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    n = Nsh(args.port, logfile=os.path.join(args.out, "serial_raw.log"))
    try:
        if args.reset:
            n.reset_board()
        ok = n.wait_boot_prompt()
        print("Boot prompt detected:", ok)
        for idx, c in enumerate(args.cmd):
            print(f"=== CMD {idx}: {c} ===", flush=True)
            txt, completed = n.cmd(c, timeout=args.timeout)
            fn = os.path.join(args.out, f"{idx:02d}_{re.sub(r'[^A-Za-z0-9_.-]+', '_', c)[:50]}.log")
            with open(fn, "w", encoding="utf-8") as f:
                f.write(txt)
            print(txt[:3000], flush=True)
            print(f"[completed_marker={completed}, saved={fn}]", flush=True)
    finally:
        n.close()
