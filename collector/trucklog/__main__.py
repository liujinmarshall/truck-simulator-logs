"""Command line: python -m trucklog ingest|summary [--logs DIR] [--db FILE]"""

from __future__ import annotations

import argparse
import os
import sys
import time
from pathlib import Path

from .db import connect
from .ingest import Ingestor, summary

GAME_NAMES = {"eut2": "欧卡 2", "ats": "美卡"}


def default_logs_dir() -> Path:
    env = os.environ.get("TRUCKLOG_DIR")
    if env:
        return Path(env)
    if sys.platform == "win32":
        # Same folder the plugin uses: Documents\TruckLogs.
        return Path.home() / "Documents" / "TruckLogs"
    return Path.home() / ".local/share/TruckLogs"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="trucklog")
    parser.add_argument("command", choices=["ingest", "summary", "watch"])
    parser.add_argument("--logs", type=Path, default=None, help="plugin output folder")
    parser.add_argument("--db", type=Path, default=Path("trucklog.sqlite"))
    parser.add_argument("--interval", type=float, default=10.0, help="watch: seconds between scans")
    args = parser.parse_args(argv)

    logs = args.logs or default_logs_dir()
    conn = connect(args.db)
    ingestor = Ingestor(conn)

    if args.command == "ingest":
        print(f"读取 {logs}：新增 {ingestor.ingest_dir(logs)} 条记录")
    elif args.command == "watch":
        print(f"监视 {logs}，每 {args.interval:g} 秒扫描一次，Ctrl+C 退出")
        try:
            while True:
                n = ingestor.ingest_dir(logs)
                if n:
                    print(f"新增 {n} 条记录")
                time.sleep(args.interval)
        except KeyboardInterrupt:
            pass
    else:
        for s in summary(conn):
            name = GAME_NAMES.get(s["game_id"], s["game_id"])
            print(
                f"{name}: 里程 {s['driven_km']} km，交货 {s['jobs_delivered']} 单，取消 {s['jobs_cancelled']} 单，"
                f"收入 {s['revenue']}，罚款 {s['fines']}，过路费 {s['tolls']}，"
                f"轮渡 {s['ferry']}，火车 {s['train']}，违约金 {s['cancel_penalties']}，净收入 {s['net']}"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
