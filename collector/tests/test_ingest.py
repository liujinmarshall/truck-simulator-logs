import json
import os
import subprocess
from pathlib import Path

import pytest

from trucklog.db import connect
from trucklog.ingest import Ingestor, summary

JOB = {
    "cargo": "Tractors", "cargo.id": "tractors", "cargo.mass": 18000,
    "source.city": "Berlin", "source.city.id": "berlin",
    "source.company": "Stokes", "source.company.id": "stokes",
    "destination.city": "Praha", "destination.city.id": "praha",
    "destination.company": "Tradeaux", "destination.company.id": "tradeaux",
    "income": 12345, "job.market": "cargo_market",
}
JOB2 = dict(JOB, **{"destination.city": "Wien", "destination.city.id": "wien", "income": 5000})


def rec(type_, **kw):
    kw.setdefault("ts", "2026-12-13T10:00:00.000Z")
    return json.dumps({"type": type_, **kw}, ensure_ascii=False)


def pos(x, odo):
    return rec("pos", x=x, y=0, z=0, heading=0, speed=20, odometer=odo)


def write(path: Path, lines, partial: str = ""):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "a", encoding="utf-8") as f:
        for line in lines:
            f.write(line + "\n")
        f.write(partial)


@pytest.fixture
def conn(tmp_path):
    return connect(tmp_path / "t.sqlite")


def test_full_job_lifecycle(tmp_path, conn):
    logs = tmp_path / "logs"
    write(logs / "eut2" / "20261213-100000.jsonl", [
        rec("session_start", game_id="eut2", game_name="Euro Truck Simulator 2", plugin_version="0.1.0"),
        rec("config", id="truck", attrs={"brand": "Scania"}),
        rec("config", id="job", attrs=JOB),
        rec("resume"),
        pos(0, 100.0), pos(20, 100.02), pos(40, 100.04),
        rec("event", id="player.tollgate.paid", attrs={"pay.amount": 25}, x=40, z=0),
        rec("event", id="player.fined", attrs={"fine.offence": "speeding", "fine.amount": 250}),
        # Old save loaded: job disappears, then the same job comes back.
        rec("config", id="job", attrs={}),
        rec("config", id="job", attrs=JOB),
        pos(60, 100.06),
        pos(5000, 150.0),  # ferry teleport: not driving
        rec("event", id="player.use.ferry",
            attrs={"pay.amount": 300, "source.name": "Rostock", "target.name": "Trelleborg"}),
        pos(5020, 150.02),
        rec("event", id="job.delivered", attrs={"revenue": 12000, "earned.xp": 300, "distance.km": 0.1}),
        rec("config", id="job", attrs={}),
        pos(5040, 150.04),  # free driving
        rec("config", id="job", attrs=JOB2),
        rec("event", id="job.cancelled", attrs={"cancel.penalty": 800}),
        rec("session_end"),
    ])
    Ingestor(conn).ingest_dir(logs)

    jobs = conn.execute("SELECT * FROM jobs ORDER BY id").fetchall()
    assert len(jobs) == 2
    j1, j2 = jobs
    assert j1["status"] == "delivered"
    assert (j1["source_city"], j1["destination_city"], j1["cargo"]) == ("Berlin", "Praha", "Tractors")
    assert j1["planned_income"] == 12345 and j1["revenue"] == 12000
    assert j1["driven_km"] == pytest.approx(0.08, abs=1e-6)  # 4 x 20 m, ferry jump excluded
    assert j2["status"] == "cancelled" and j2["cancel_penalty"] == 800

    expenses = {r["kind"]: r for r in conn.execute("SELECT * FROM expenses")}
    assert expenses["toll"]["amount"] == 25 and expenses["toll"]["job_id"] == j1["id"]
    assert expenses["fine"]["detail"] == "speeding"
    assert expenses["ferry"]["detail"] == "Rostock -> Trelleborg"

    points = conn.execute("SELECT job_id FROM points ORDER BY id").fetchall()
    assert [p["job_id"] for p in points] == [j1["id"]] * 6 + [None]

    (s,) = summary(conn)
    assert s["jobs_delivered"] == 1 and s["jobs_cancelled"] == 1
    assert s["driven_km"] == pytest.approx(0.1)
    assert s["net"] == 12000 - 25 - 250 - 300 - 800


def test_incremental_reads_only_complete_lines(tmp_path, conn):
    f = tmp_path / "logs" / "ats" / "20261213-100000.jsonl"
    write(f, [rec("session_start", game_id="ats"), rec("config", id="job", attrs=JOB)],
          partial='{"type":"event","id":"job.deli')
    ing = Ingestor(conn)
    assert ing.ingest_dir(tmp_path / "logs") == 2
    with open(f, "a", encoding="utf-8") as fh:
        fh.write('vered","attrs":{"revenue":500}}\n')
    assert ing.ingest_dir(tmp_path / "logs") == 1
    assert ing.ingest_dir(tmp_path / "logs") == 0
    assert conn.execute("SELECT status, revenue FROM jobs").fetchone()[:] == ("delivered", 500)


def test_job_continues_across_sessions(tmp_path, conn):
    logs = tmp_path / "logs"
    write(logs / "eut2" / "20261213-100000.jsonl",
          [rec("session_start"), rec("config", id="job", attrs=JOB), pos(0, 10.0), rec("session_end")])
    write(logs / "eut2" / "20261214-100000.jsonl",
          [rec("session_start"), rec("config", id="job", attrs=JOB), pos(0, 10.0), pos(20, 10.02),
           rec("event", id="job.delivered", attrs={"revenue": 1})])
    Ingestor(conn).ingest_dir(logs)
    assert conn.execute("SELECT COUNT(*) FROM jobs").fetchone()[0] == 1
    assert conn.execute("SELECT COUNT(*) FROM sessions").fetchone()[0] == 2


HARNESS = os.environ.get("TRUCKLOG_HARNESS")


@pytest.mark.skipif(not HARNESS, reason="set TRUCKLOG_HARNESS to the built trucklog_harness binary")
def test_plugin_harness_output(tmp_path, conn):
    out = tmp_path / "logs"
    subprocess.run([HARNESS], check=True, env={**os.environ, "TRUCKLOG_DIR": str(out)})
    files = list((out / "eut2").glob("*.jsonl"))
    assert len(files) == 1
    records = [json.loads(line) for line in files[0].read_text(encoding="utf-8").splitlines()]
    types = [r["type"] for r in records]
    assert types[0] == "session_start" and types[-1] == "session_end"
    assert types.count("config") == 2  # job set + job cleared; duplicate and controls dropped
    assert records[0]["gameplay_events"] is True
    pos_count = types.count("pos")
    # 30 s + 20 s driving at 1 Hz, plus idle keep-alive samples, nothing while paused.
    assert 49 <= pos_count <= 54

    Ingestor(conn).ingest_dir(out)
    (s,) = summary(conn)
    assert s["jobs_delivered"] == 1
    assert s["revenue"] == 12345
    assert s["tolls"] == 25 and s["fines"] == 250
    # 1000 m driven between samples; movement while paused has no sample after it.
    assert s["driven_km"] == pytest.approx(1.0, abs=0.01)
