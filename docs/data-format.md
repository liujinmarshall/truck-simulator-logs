# 插件输出格式（JSONL）

插件每次游戏启动新建一个文件：

- Windows：`文档\TruckLogs\<game_id>\YYYYMMDD-HHMMSS.jsonl`
- Linux：`~/.local/share/TruckLogs/<game_id>/...`
- 设置环境变量 `TRUCKLOG_DIR` 可以改目录。

`game_id` 是 `eut2`（欧卡 2）或 `ats`（美卡）。每行一个 JSON 对象，写完立即 flush，游戏崩溃也不丢已写内容。

每条记录都有：

| 字段 | 说明 |
|---|---|
| `type` | 记录类型，见下表 |
| `ts` | 真实时间，UTC，ISO 8601，精确到毫秒 |
| `game_time` | 游戏内时间（从第 0 天 0 点起的分钟数），拿到之前不写 |

## 记录类型

| type | 何时写 | 其他字段 |
|---|---|---|
| `session_start` | 插件加载 | `game_id`, `game_name`, `telemetry_game_version_major/minor`, `telemetry_api_version`, `plugin_version`, `gameplay_events` |
| `session_end` | 游戏退出 | — |
| `pause` / `resume` | 暂停、进菜单 / 继续 | — |
| `config` | 订单、卡车、挂车配置变化（重复的不写） | `id`（`job` / `truck` / `trailer.N`），`attrs` 原样输出 SDK 属性 |
| `event` | 游戏事件 | `id`，`attrs`，发生时的 `x`、`z` |
| `pos` | 行驶中约每秒一次；停着不动时每 30 秒一次；暂停时不写 | `x`, `y`, `z`（世界坐标，米），`heading`（0–1，一圈），`speed`（m/s，倒车为负），`odometer`（km） |

### `config` / `job` 的主要属性

`cargo`, `cargo.id`, `cargo.mass`（kg），`source.city`, `source.city.id`, `source.company`, `source.company.id`，
`destination.*` 同上，`income`（预计收入），`planned_distance.km`，`job.market`（`cargo_market` / `freight_market` / `quick_job` / `external_contracts` …），`is.special.job`。
`attrs` 为空对象表示当前没有订单。

### `event` 的 `id` 与属性

| id | 属性 |
|---|---|
| `job.delivered` | `revenue`, `earned.xp`, `cargo.damage`（0–1），`distance.km`, `delivery.time`（游戏分钟），`auto.park.used`, `auto.load.used` |
| `job.cancelled` | `cancel.penalty` |
| `player.fined` | `fine.offence`（`speeding`、`red_signal`、`crash` …），`fine.amount` |
| `player.tollgate.paid` | `pay.amount` |
| `player.use.ferry` / `player.use.train` | `pay.amount`, `source.name`, `target.name`, `source.id`, `target.id` |

金额都是游戏本币（欧卡 2 欧元，美卡美元）。
