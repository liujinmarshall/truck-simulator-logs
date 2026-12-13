"""Reads the plugin's JSONL files into SQLite, incrementally.

Each call to ``ingest_dir`` continues where the previous one stopped, so it
can run repeatedly while the game is writing (only complete lines are read).
"""

from __future__ import annotations

import json
import sqlite3
from pathlib import Path

# Odometer deltas above this between two ~1 s samples are teleports
# (ferry, train, save load, truck change) and are not counted as driving.
MAX_ODOMETER_STEP_KM = 2.0

JOB_FIELDS = {
    "cargo": "cargo",
    "cargo.id": "cargo_id",
    "cargo.mass": "cargo_mass_kg",
    "source.city": "source_city",
    "source.city.id": "source_city_id",
    "source.company": "source_company",
    "source.company.id": "source_company_id",
    "destination.city": "destination_city",
    "destination.city.id": "destination_city_id",
    "destination.company": "destination_company",
    "destination.company.id": "destination_company_id",
    "job.market": "market",
    "income": "planned_income",
    "planned_distance.km": "planned_distance_km",
}

KEY_FIELDS = (
    "source.company.id", "source.city.id", "destination.company.id",
    "destination.city.id", "cargo.id", "income",
)

EXPENSE_EVENTS = {
    "player.fined": "fine",
    "player.tollgate.paid": "toll",
    "player.use.ferry": "ferry",
    "player.use.train": "train",
}


def job_key(attrs: dict) -> str:
    return json.dumps([attrs.get(k) for k in KEY_FIELDS], ensure_ascii=False)


class Ingestor:
    def __init__(self, conn: sqlite3.Connection):
        self.conn = conn

    # --- state helpers ---------------------------------------------------

    def _state(self, game_id: str) -> sqlite3.Row:
        self.conn.execute("INSERT OR IGNORE INTO game_state(game_id) VALUES (?)", (game_id,))
        return self.conn.execute("SELECT * FROM game_state WHERE game_id = ?", (game_id,)).fetchone()

    def _set_state(self, game_id: str, **values) -> None:
        cols = ", ".join(f"{k} = ?" for k in values)
        self.conn.execute(f"UPDATE game_state SET {cols} WHERE game_id = ?", (*values.values(), game_id))

    def _current_job(self, game_id: str) -> sqlite3.Row | None:
        job_id = self._state(game_id)["current_job_id"]
        if job_id is None:
            return None
        return self.conn.execute("SELECT * FROM jobs WHERE id = ?", (job_id,)).fetchone()

    def _active_job_id(self, game_id: str) -> int | None:
        job = self._current_job(game_id)
        return job["id"] if job is not None and job["status"] == "active" else None

    # --- files -----------------------------------------------------------

    def ingest_dir(self, root: str | Path) -> int:
        """Ingests every <root>/<game_id>/*.jsonl file. Returns new record count."""
        root = Path(root)
        count = 0
        for game_dir in sorted(p for p in root.iterdir() if p.is_dir()):
            # File names are local timestamps, so name order is time order.
            for path in sorted(game_dir.glob("*.jsonl")):
                count += self.ingest_file(path, game_dir.name)
        return count

    def ingest_file(self, path: Path, game_id: str) -> int:
        key = str(path.resolve())
        row = self.conn.execute("SELECT * FROM files WHERE path = ?", (key,)).fetchone()
        offset = row["offset"] if row else 0
        session_id = row["session_id"] if row else None
        if row is None:
            self.conn.execute("INSERT INTO files(path, game_id) VALUES (?, ?)", (key, game_id))

        with open(path, "rb") as f:
            f.seek(offset)
            data = f.read()
        end = data.rfind(b"\n")
        if end < 0:
            return 0
        count = 0
        for raw in data[: end + 1].splitlines():
            if not raw.strip():
                continue
            try:
                rec = json.loads(raw.decode("utf-8", errors="replace"))
            except json.JSONDecodeError:
                continue
            session_id = self.handle(rec, game_id, session_id)
            count += 1
        self.conn.execute(
            "UPDATE files SET offset = ?, session_id = ? WHERE path = ?",
            (offset + end + 1, session_id, key),
        )
        self.conn.commit()
        return count

    # --- records ---------------------------------------------------------

    def handle(self, rec: dict, game_id: str, session_id: int | None) -> int | None:
        kind = rec.get("type")
        ts = rec.get("ts")
        if kind == "session_start":
            cur = self.conn.execute(
                "INSERT INTO sessions(game_id, game_name, plugin_version, started_at) VALUES (?, ?, ?, ?)",
                (game_id, rec.get("game_name"), rec.get("plugin_version"), ts),
            )
            return cur.lastrowid
        if session_id is not None:
            self.conn.execute("UPDATE sessions SET ended_at = ? WHERE id = ?", (ts, session_id))
        if kind == "config":
            self._on_config(rec, game_id, ts)
        elif kind == "event":
            self._on_event(rec, game_id, session_id, ts)
        elif kind == "pos":
            self._on_pos(rec, game_id, session_id, ts)
        return session_id

    def _on_config(self, rec: dict, game_id: str, ts: str | None) -> None:
        attrs = rec.get("attrs") or {}
        cfg_id = rec.get("id")
        if cfg_id == "truck":
            self._set_state(game_id, last_odometer=None)  # different truck, different odometer
            return
        if cfg_id != "job":
            return
        current = self._current_job(game_id)
        if not attrs:
            # Job cleared. Normally it already ended via job.delivered/cancelled;
            # otherwise (e.g. an older save loaded) mark it abandoned but remember
            # it, because loading the same save again brings the job back.
            if current is not None and current["status"] == "active":
                self.conn.execute(
                    "UPDATE jobs SET status = 'abandoned', ended_at = ? WHERE id = ?", (ts, current["id"])
                )
            return
        key = job_key(attrs)
        if current is not None and current["job_key"] == key and current["status"] in ("active", "abandoned"):
            if current["status"] == "abandoned":
                self.conn.execute(
                    "UPDATE jobs SET status = 'active', ended_at = NULL WHERE id = ?", (current["id"],)
                )
            return
        if current is not None and current["status"] == "active":
            self.conn.execute(
                "UPDATE jobs SET status = 'abandoned', ended_at = ? WHERE id = ?", (ts, current["id"])
            )
        cols = {"game_id": game_id, "started_at": ts, "job_key": key}
        for src, col in JOB_FIELDS.items():
            if src in attrs:
                cols[col] = attrs[src]
        cur = self.conn.execute(
            f"INSERT INTO jobs({', '.join(cols)}) VALUES ({', '.join('?' * len(cols))})",
            tuple(cols.values()),
        )
        self._set_state(game_id, current_job_id=cur.lastrowid)

    def _on_event(self, rec: dict, game_id: str, session_id: int | None, ts: str | None) -> None:
        event_id = rec.get("id")
        attrs = rec.get("attrs") or {}
        if event_id in ("job.delivered", "job.cancelled"):
            job_id = self._active_job_id(game_id)
            if job_id is None:
                # No job config seen (e.g. plugin installed mid-job): keep the money anyway.
                cur = self.conn.execute(
                    "INSERT INTO jobs(game_id, started_at, job_key) VALUES (?, ?, '[]')", (game_id, ts)
                )
                job_id = cur.lastrowid
            if event_id == "job.delivered":
                self.conn.execute(
                    """UPDATE jobs SET status = 'delivered', ended_at = ?, revenue = ?, earned_xp = ?,
                       cargo_damage = ?, reported_distance_km = ?, delivery_time_min = ? WHERE id = ?""",
                    (ts, attrs.get("revenue"), attrs.get("earned.xp"), attrs.get("cargo.damage"),
                     attrs.get("distance.km"), attrs.get("delivery.time"), job_id),
                )
            else:
                self.conn.execute(
                    "UPDATE jobs SET status = 'cancelled', ended_at = ?, cancel_penalty = ? WHERE id = ?",
                    (ts, attrs.get("cancel.penalty", 0), job_id),
                )
            self._set_state(game_id, current_job_id=None)
            return
        kind = EXPENSE_EVENTS.get(event_id)
        if kind is None:
            return
        if kind == "fine":
            amount, detail = attrs.get("fine.amount", 0), attrs.get("fine.offence")
        else:
            amount = attrs.get("pay.amount", 0)
            detail = None
            if kind in ("ferry", "train"):
                detail = f"{attrs.get('source.name', '?')} -> {attrs.get('target.name', '?')}"
        self.conn.execute(
            "INSERT INTO expenses(game_id, job_id, session_id, ts, kind, amount, detail, x, z) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (game_id, self._active_job_id(game_id), session_id, ts, kind, amount, detail,
             rec.get("x"), rec.get("z")),
        )

    def _on_pos(self, rec: dict, game_id: str, session_id: int | None, ts: str | None) -> None:
        job_id = self._active_job_id(game_id)
        odo = rec.get("odometer")
        self.conn.execute(
            "INSERT INTO points(game_id, session_id, job_id, ts, game_time, x, y, z, heading, speed, odometer) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (game_id, session_id, job_id, ts, rec.get("game_time"), rec["x"], rec.get("y"), rec["z"],
             rec.get("heading"), rec.get("speed"), odo),
        )
        if odo is None:
            return
        state = self._state(game_id)
        last = state["last_odometer"]
        if last is not None:
            delta = odo - last
            if 0 < delta <= MAX_ODOMETER_STEP_KM:
                self._set_state(game_id, total_driven_km=state["total_driven_km"] + delta)
                if job_id is not None:
                    self.conn.execute("UPDATE jobs SET driven_km = driven_km + ? WHERE id = ?", (delta, job_id))
        self._set_state(game_id, last_odometer=odo)


def summary(conn: sqlite3.Connection) -> list[dict]:
    """Totals per game: distance, jobs and money."""
    out = []
    for st in conn.execute("SELECT * FROM game_state ORDER BY game_id"):
        g = st["game_id"]
        jobs = conn.execute(
            """SELECT
                 SUM(status = 'delivered') AS delivered,
                 SUM(status = 'cancelled') AS cancelled,
                 COALESCE(SUM(CASE WHEN status = 'delivered' THEN revenue END), 0) AS revenue,
                 COALESCE(SUM(cancel_penalty), 0) AS penalties
               FROM jobs WHERE game_id = ?""",
            (g,),
        ).fetchone()
        expenses = {
            r["kind"]: r["total"]
            for r in conn.execute(
                "SELECT kind, SUM(amount) AS total FROM expenses WHERE game_id = ? GROUP BY kind", (g,)
            )
        }
        costs = jobs["penalties"] + sum(expenses.values())
        out.append({
            "game_id": g,
            "driven_km": round(st["total_driven_km"], 1),
            "jobs_delivered": jobs["delivered"] or 0,
            "jobs_cancelled": jobs["cancelled"] or 0,
            "revenue": jobs["revenue"],
            "fines": expenses.get("fine", 0),
            "tolls": expenses.get("toll", 0),
            "ferry": expenses.get("ferry", 0),
            "train": expenses.get("train", 0),
            "cancel_penalties": jobs["penalties"],
            "net": jobs["revenue"] - costs,
        })
    return out
