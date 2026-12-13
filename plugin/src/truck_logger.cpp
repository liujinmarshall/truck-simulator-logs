// truck_logger: SCS Telemetry SDK plugin for ETS2 / ATS.
//
// Writes one JSONL file per game launch with:
//   - job / truck / trailer configuration changes
//   - gameplay events (job delivered / cancelled, fines, tolls, ferry, train)
//   - truck position samples (about once per second while driving)
//
// See docs/data-format.md for the record layout.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#endif

#include "scssdk_telemetry.h"
#include "common/scssdk_telemetry_common_configs.h"
#include "common/scssdk_telemetry_common_channels.h"
#include "common/scssdk_telemetry_common_gameplay_events.h"
#include "common/scssdk_telemetry_truck_common_channels.h"

#include "json_line.hpp"

#ifndef TRUCKLOG_VERSION
#define TRUCKLOG_VERSION "0.1.0"
#endif

#ifdef _WIN32
// Exported through truck_logger.def: the SDK header already declares these
// functions, and MSVC rejects adding __declspec(dllexport) afterwards.
#define TRUCKLOG_EXPORT extern "C"
#else
#define TRUCKLOG_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace fs = std::filesystem;
using trucklog::JsonLine;

namespace {

// Position sampling: at most one sample per interval, and only if the truck
// moved, except for a periodic keep-alive sample while standing still.
constexpr scs_timestamp_t kSampleIntervalUs = 1000000;     // 1 s
constexpr scs_timestamp_t kIdleSampleIntervalUs = 30000000; // 30 s
constexpr double kMinMoveMeters = 2.0;

struct State {
    std::FILE *out = nullptr;
    scs_log_t game_log = nullptr;
    std::string game_id;

    bool paused = true;  // Telemetry starts in paused state.
    scs_timestamp_t sim_time = 0;

    bool have_placement = false;
    scs_value_dplacement_t placement{};
    float speed = 0.0f;
    float odometer = 0.0f;
    bool have_game_time = false;
    scs_u32_t game_time = 0;

    bool have_last_sample = false;
    scs_timestamp_t last_sample_time = 0;
    double last_x = 0.0, last_z = 0.0;

    std::map<std::string, std::string> last_config;
};

State *g = nullptr;

void log_msg(scs_log_type_t type, const std::string &msg) {
    if (g && g->game_log) g->game_log(type, ("[trucklog] " + msg).c_str());
}

std::string utc_now_iso() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1,
                  tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms));
    return buf;
}

std::string local_file_stamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

fs::path base_dir() {
#ifdef _WIN32
    if (const wchar_t *env = _wgetenv(L"TRUCKLOG_DIR"); env && *env) return fs::path(env);
    PWSTR docs = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) {
        result = fs::path(docs) / L"TruckLogs";
    }
    CoTaskMemFree(docs);
    if (!result.empty()) return result;
    return fs::path(L"TruckLogs");
#else
    if (const char *env = std::getenv("TRUCKLOG_DIR"); env && *env) return fs::path(env);
    if (const char *home = std::getenv("HOME"); home && *home) return fs::path(home) / ".local/share/TruckLogs";
    return fs::path("TruckLogs");
#endif
}

std::FILE *open_output(const std::string &game_id, std::string &path_out) {
    std::error_code ec;
    const fs::path dir = base_dir() / game_id;
    fs::create_directories(dir, ec);
    const fs::path file = dir / (local_file_stamp() + ".jsonl");
    path_out = file.u8string().c_str();
#ifdef _WIN32
    return _wfopen(file.c_str(), L"ab");
#else
    return std::fopen(file.c_str(), "ab");
#endif
}

// Every record carries the wall-clock time and the in-game time (minutes).
void write(JsonLine &line) {
    if (!g || !g->out) return;
    line.add("ts", utc_now_iso());
    if (g->have_game_time) line.add_uint("game_time", g->game_time);
    const std::string s = line.finish() + "\n";
    std::fwrite(s.data(), 1, s.size(), g->out);
    std::fflush(g->out);  // Survive game crashes; volume is ~1 line per second.
}

void write_position(const char *reason) {
    JsonLine line("pos");
    line.add("x", g->placement.position.x)
        .add("y", g->placement.position.y)
        .add("z", g->placement.position.z)
        .add("heading", g->placement.orientation.heading, 5)
        .add("speed", g->speed, 4)
        .add("odometer", g->odometer, 8);
    if (reason) line.add("reason", reason);
    write(line);
    g->have_last_sample = true;
    g->last_sample_time = g->sim_time;
    g->last_x = g->placement.position.x;
    g->last_z = g->placement.position.z;
}

// --- Event callbacks -------------------------------------------------------

SCSAPI_VOID on_frame_start(const scs_event_t, const void *const event_info, const scs_context_t) {
    const auto *info = static_cast<const scs_telemetry_frame_start_t *>(event_info);
    if (info->flags & SCS_TELEMETRY_FRAME_START_FLAG_timer_restart) g->have_last_sample = false;
    g->sim_time = info->paused_simulation_time;
}

SCSAPI_VOID on_frame_end(const scs_event_t, const void *const, const scs_context_t) {
    if (g->paused || !g->have_placement) return;
    if (!g->have_last_sample) {
        write_position(nullptr);
        return;
    }
    const scs_timestamp_t elapsed = g->sim_time - g->last_sample_time;
    if (g->sim_time < g->last_sample_time) {
        g->have_last_sample = false;  // Timer went backwards (e.g. profile reload).
        return;
    }
    if (elapsed < kSampleIntervalUs) return;
    const double dx = g->placement.position.x - g->last_x;
    const double dz = g->placement.position.z - g->last_z;
    if (std::sqrt(dx * dx + dz * dz) >= kMinMoveMeters || elapsed >= kIdleSampleIntervalUs) {
        write_position(nullptr);
    }
}

SCSAPI_VOID on_pause(const scs_event_t event, const void *const, const scs_context_t) {
    const bool paused = (event == SCS_TELEMETRY_EVENT_paused);
    if (paused == g->paused) return;
    g->paused = paused;
    JsonLine line(paused ? "pause" : "resume");
    write(line);
}

bool is_logged_config(const std::string &id) {
    return id == SCS_TELEMETRY_CONFIG_job || id == SCS_TELEMETRY_CONFIG_truck ||
           id.rfind(SCS_TELEMETRY_CONFIG_trailer, 0) == 0;
}

SCSAPI_VOID on_configuration(const scs_event_t, const void *const event_info, const scs_context_t) {
    const auto *info = static_cast<const scs_telemetry_configuration_t *>(event_info);
    const std::string id = info->id;
    if (!is_logged_config(id)) return;
    const std::string attrs = trucklog::attributes_to_json(info->attributes);
    // The game resends unchanged configurations, e.g. after loading a save.
    auto it = g->last_config.find(id);
    if (it != g->last_config.end() && it->second == attrs) return;
    g->last_config[id] = attrs;
    JsonLine line("config");
    line.add("id", id).add_raw("attrs", attrs);
    write(line);
}

SCSAPI_VOID on_gameplay(const scs_event_t, const void *const event_info, const scs_context_t) {
    const auto *info = static_cast<const scs_telemetry_gameplay_event_t *>(event_info);
    JsonLine line("event");
    line.add("id", info->id).add_raw("attrs", trucklog::attributes_to_json(info->attributes));
    if (g->have_placement) {
        line.add("x", g->placement.position.x).add("z", g->placement.position.z);
    }
    write(line);
}

// --- Channel callbacks -----------------------------------------------------

SCSAPI_VOID on_placement(const scs_string_t, const scs_u32_t, const scs_value_t *const value, const scs_context_t) {
    if (!value) {
        g->have_placement = false;
        return;
    }
    g->have_placement = true;
    g->placement = value->value_dplacement;
}

SCSAPI_VOID on_float(const scs_string_t, const scs_u32_t, const scs_value_t *const value, const scs_context_t ctx) {
    *static_cast<float *>(ctx) = value ? value->value_float.value : 0.0f;
}

SCSAPI_VOID on_game_time(const scs_string_t, const scs_u32_t, const scs_value_t *const value, const scs_context_t) {
    g->have_game_time = value != nullptr;
    if (value) g->game_time = value->value_u32.value;
}

}  // namespace

// --- SDK entry points ------------------------------------------------------

TRUCKLOG_EXPORT SCSAPI_RESULT scs_telemetry_init(const scs_u32_t version, const scs_telemetry_init_params_t *const params) {
    if (version != SCS_TELEMETRY_VERSION_1_00 && version != SCS_TELEMETRY_VERSION_1_01) {
        return SCS_RESULT_unsupported;  // The game retries with a lower version.
    }
    const auto *p = static_cast<const scs_telemetry_init_params_v100_t *>(params);

    g = new State();
    g->game_log = p->common.log;
    g->game_id = p->common.game_id;

    std::string path;
    g->out = open_output(g->game_id, path);
    if (!g->out) {
        log_msg(SCS_LOG_TYPE_error, "cannot open output file: " + path);
        delete g;
        g = nullptr;
        return SCS_RESULT_generic_error;
    }

    const bool events_ok =
        p->register_for_event(SCS_TELEMETRY_EVENT_frame_start, on_frame_start, nullptr) == SCS_RESULT_ok &&
        p->register_for_event(SCS_TELEMETRY_EVENT_frame_end, on_frame_end, nullptr) == SCS_RESULT_ok &&
        p->register_for_event(SCS_TELEMETRY_EVENT_paused, on_pause, nullptr) == SCS_RESULT_ok &&
        p->register_for_event(SCS_TELEMETRY_EVENT_started, on_pause, nullptr) == SCS_RESULT_ok &&
        p->register_for_event(SCS_TELEMETRY_EVENT_configuration, on_configuration, nullptr) == SCS_RESULT_ok;
    if (!events_ok) {
        log_msg(SCS_LOG_TYPE_error, "cannot register basic events");
        std::fclose(g->out);
        delete g;
        g = nullptr;
        return SCS_RESULT_generic_error;
    }
    // Gameplay events exist since ETS2 1.35 / ATS 1.35; older games just lack them.
    const bool gameplay_ok =
        p->register_for_event(SCS_TELEMETRY_EVENT_gameplay, on_gameplay, nullptr) == SCS_RESULT_ok;

    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_world_placement, SCS_U32_NIL, SCS_VALUE_TYPE_dplacement,
                            SCS_TELEMETRY_CHANNEL_FLAG_no_value, on_placement, nullptr);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_speed, SCS_U32_NIL, SCS_VALUE_TYPE_float,
                            SCS_TELEMETRY_CHANNEL_FLAG_none, on_float, &g->speed);
    p->register_for_channel(SCS_TELEMETRY_TRUCK_CHANNEL_odometer, SCS_U32_NIL, SCS_VALUE_TYPE_float,
                            SCS_TELEMETRY_CHANNEL_FLAG_none, on_float, &g->odometer);
    p->register_for_channel(SCS_TELEMETRY_CHANNEL_game_time, SCS_U32_NIL, SCS_VALUE_TYPE_u32,
                            SCS_TELEMETRY_CHANNEL_FLAG_no_value, on_game_time, nullptr);

    JsonLine line("session_start");
    line.add("game_id", g->game_id)
        .add("game_name", p->common.game_name)
        .add_uint("telemetry_game_version_major", SCS_GET_MAJOR_VERSION(p->common.game_version))
        .add_uint("telemetry_game_version_minor", SCS_GET_MINOR_VERSION(p->common.game_version))
        .add_uint("telemetry_api_version", version)
        .add("plugin_version", TRUCKLOG_VERSION)
        .add_bool("gameplay_events", gameplay_ok);
    write(line);

    log_msg(SCS_LOG_TYPE_message, std::string("v" TRUCKLOG_VERSION " writing to ") + path +
                                      (gameplay_ok ? "" : " (gameplay events unavailable)"));
    return SCS_RESULT_ok;
}

TRUCKLOG_EXPORT SCSAPI_VOID scs_telemetry_shutdown(void) {
    if (!g) return;
    JsonLine line("session_end");
    write(line);
    if (g->out) std::fclose(g->out);
    delete g;
    g = nullptr;
}

#ifdef _WIN32
BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) { return TRUE; }
#endif
