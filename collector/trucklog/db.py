"""SQLite schema shared by the collector (and later the web server)."""

from __future__ import annotations

import sqlite3
from pathlib import Path

SCHEMA = """
CREATE TABLE IF NOT EXISTS files (
    path        TEXT PRIMARY KEY,
    game_id     TEXT NOT NULL,
    offset      INTEGER NOT NULL DEFAULT 0,
    session_id  INTEGER REFERENCES sessions(id)
);

CREATE TABLE IF NOT EXISTS sessions (
    id              INTEGER PRIMARY KEY,
    game_id         TEXT NOT NULL,
    game_name       TEXT,
    plugin_version  TEXT,
    started_at      TEXT,
    ended_at        TEXT
);

CREATE TABLE IF NOT EXISTS jobs (
    id                   INTEGER PRIMARY KEY,
    game_id              TEXT NOT NULL,
    status               TEXT NOT NULL DEFAULT 'active',  -- active / delivered / cancelled / abandoned
    started_at           TEXT,
    ended_at             TEXT,
    cargo                TEXT,
    cargo_id             TEXT,
    cargo_mass_kg        REAL,
    source_city          TEXT,
    source_city_id       TEXT,
    source_company       TEXT,
    source_company_id    TEXT,
    destination_city     TEXT,
    destination_city_id  TEXT,
    destination_company  TEXT,
    destination_company_id TEXT,
    market               TEXT,
    planned_income       INTEGER,
    planned_distance_km  REAL,
    revenue              INTEGER,
    cancel_penalty       INTEGER,
    earned_xp            INTEGER,
    cargo_damage         REAL,
    reported_distance_km REAL,   -- from job.delivered
    driven_km            REAL NOT NULL DEFAULT 0,  -- odometer sum while on this job
    delivery_time_min    INTEGER,
    job_key              TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS expenses (
    id          INTEGER PRIMARY KEY,
    game_id     TEXT NOT NULL,
    job_id      INTEGER REFERENCES jobs(id),
    session_id  INTEGER REFERENCES sessions(id),
    ts          TEXT,
    kind        TEXT NOT NULL,   -- fine / toll / ferry / train
    amount      INTEGER NOT NULL,
    detail      TEXT,            -- fine offence, or "source -> target"
    x           REAL,
    z           REAL
);

CREATE TABLE IF NOT EXISTS points (
    id          INTEGER PRIMARY KEY,
    game_id     TEXT NOT NULL,
    session_id  INTEGER REFERENCES sessions(id),
    job_id      INTEGER REFERENCES jobs(id),
    ts          TEXT,
    game_time   INTEGER,
    x           REAL NOT NULL,
    y           REAL,
    z           REAL NOT NULL,
    heading     REAL,
    speed       REAL,
    odometer    REAL
);
CREATE INDEX IF NOT EXISTS points_job ON points(job_id);
CREATE INDEX IF NOT EXISTS points_session ON points(session_id);

-- Per-game ingest state that must survive across files and runs.
CREATE TABLE IF NOT EXISTS game_state (
    game_id         TEXT PRIMARY KEY,
    current_job_id  INTEGER,
    last_odometer   REAL,
    total_driven_km REAL NOT NULL DEFAULT 0
);
"""


def connect(path: str | Path) -> sqlite3.Connection:
    conn = sqlite3.connect(str(path))
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys = ON")
    conn.executescript(SCHEMA)
    return conn
