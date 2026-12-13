# Truck Simulator Logs

自托管的欧卡 2 / 美卡跑车日志。游戏电脑上的遥测插件记录每一单（起终点、货物、收入、罚款、过路费、轮渡/火车）和行驶轨迹，采集程序把它们整理进 SQLite，之后由网站用 Leaflet 回放路线、统计里程和收入。

```
游戏 ──SCS Telemetry SDK──▶ truck_logger.dll ──JSONL──▶ collector (Python) ──▶ SQLite ──▶ 网站（待做）
```

## 目录

| 路径 | 内容 |
|---|---|
| `plugin/` | C++ 遥测插件（`truck_logger.dll`），以及模拟游戏调用的测试程序 |
| `collector/` | Python 采集程序：读取插件输出，写入 SQLite，统计 |
| `docs/data-format.md` | 插件输出格式 |
| `third_party/scs_sdk/` | SCS Telemetry SDK 头文件（MIT 许可，见目录内 `sdk_license.txt`） |

## 插件

### 安装

1. 从 GitHub Actions 的 `build` 工作流下载 `truck_logger-win64`，或自己编译（见下）。
2. 把 `truck_logger.dll` 放进游戏目录的 `bin\win_x64\plugins\`（没有 `plugins` 就新建）：
   - 欧卡 2：`...\steamapps\common\Euro Truck Simulator 2\bin\win_x64\plugins\`
   - 美卡：`...\steamapps\common\American Truck Simulator\bin\win_x64\plugins\`
3. 启动游戏。游戏检测到 SDK 插件会弹一个“高级 SDK 功能”提示，点确定即可（每次启动都会弹）。
4. 日志写在 `文档\TruckLogs\eut2\` 或 `文档\TruckLogs\ats\`，每次启动一个 `.jsonl` 文件。
   游戏自己的 `文档\<游戏名>\game.log.txt` 里会有一行 `[trucklog] v0.1.0 writing to ...`。

### 编译

Windows（Visual Studio 2022）：

```
cmake -S plugin -B build -A x64
cmake --build build --config Release
```

产物是 `build\Release\truck_logger.dll`。Linux 上同样的命令会编出 `truck_logger.so`（游戏 Linux 版放在 `bin/linux_x64/plugins/`）。

### 版本兼容

插件只用 SDK 的通用接口（遥测 API 1.00/1.01），游戏会在加载时协商版本，所以新版游戏照常可用。
订单相关的事件（交货、取消、罚款、过路费、轮渡、火车）需要欧卡 2 / 美卡 1.35 及以上。
仓库里的头文件来自 SDK 1.14；官方最新是 1.17（<https://modding.scssoft.com/wiki/Documentation/Engine/SDK/Telemetry>），新增的内容本插件用不到，需要时可以直接替换 `third_party/scs_sdk/include`。

## 采集程序

需要 Python 3.10+，没有第三方依赖。

```
cd collector
python -m trucklog ingest  --db trucklog.sqlite    # 读取 文档\TruckLogs 下的新内容
python -m trucklog watch   --db trucklog.sqlite    # 每 10 秒读一次，边玩边记
python -m trucklog summary --db trucklog.sqlite    # 每个游戏的里程、单数、收入、各项支出
```

可以重复运行，只会读取新增的完整行。

整理规则：

- 收到订单配置就开一单；读档后同一单重新出现会接着记，不会重复。
- `job.delivered` / `job.cancelled` 结束订单，记录收入或违约金。
- 罚款、过路费、轮渡、火车记到当时进行中的订单上（没有订单就记成空闲时的支出）。
- 里程按里程表累计，两次采样之间跳超过 2 km（轮渡、火车、读档、换车）不算。

## 测试

```
cmake -S plugin -B build && cmake --build build
cd collector
TRUCKLOG_HARNESS=../build/trucklog_harness python -m pytest
```

`trucklog_harness` 模拟游戏调用插件：接单、开 1 km、交过路费、被罚款、交货，测试检查插件输出和采集结果。
