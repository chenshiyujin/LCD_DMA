#!/usr/bin/env python3
"""Check every repository before installing or reversing the EYE patches."""
import argparse
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
GROUPS = {"nuttx": "nuttx", "apps": "apps", "vendor-espressif": "vendor/espressif"}


def apply_tree(root, check, reverse):
    plans = []
    for group, target in GROUPS.items():
        folder = (root / target).resolve()
        files = sorted((ROOT / "patches" / group).glob("*.patch"))
        if not files or not folder.is_dir():
            raise ValueError(f"缺少补丁或目录 {folder}")
        # A tarball SDK may itself be inside an unrelated Git repository.
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(folder.parent))
        cmd = ["git", "apply", "--whitespace=error"]
        if reverse:
            cmd += ["--reverse"]
            files.reverse()
        cmd += [str(p) for p in files]
        subprocess.run(cmd + ["--check"], cwd=folder, env=env, check=True)
        print(f"PASS  {target}  ({len(files)})", flush=True)
        plans.append((folder, cmd, env))
    if not check:
        for folder, cmd, env in plans:
            subprocess.run(cmd, cwd=folder, env=env, check=True)
            print(f"OK    {folder}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--openvela", required=True, type=Path)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--reverse", action="store_true")
    args = parser.parse_args()
    try:
        apply_tree(args.openvela.expanduser(), args.check, args.reverse)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"未完成。请检查基线版本以及目录中是否已有旧补丁。\n{error}")
