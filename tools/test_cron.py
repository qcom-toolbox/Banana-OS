#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Scheduled tasks (apps/cron): what a crontab's line means and when it is due,
what is refused and why, and the times `at` understands."""
import subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
out = root / 'build/test/cron'
out.mkdir(parents=True, exist_ok=True)
subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=address,undefined', '-D_GNU_SOURCE', '-o', str(out / 'cron'),
                str(root / 'tools/tests/cron.c'), str(root / 'apps/cron/tab.c'), str(root / 'apps/cron/when.c')], check=True)
sys.exit(subprocess.run([str(out / 'cron')]).returncode)
