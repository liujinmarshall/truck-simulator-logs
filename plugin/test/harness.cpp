// Fake game that drives the plugin through a short session:
// load a job, drive ~1 km, pay a toll, get fined, deliver the job.
// Output goes to $TRUCKLOG_DIR/eut2/*.jsonl; tests/test_plugin_harness.py checks it.

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "scssdk_telemetry.h"
#include "common/scssdk_telemetry_common_configs.h"
#include "common/scssdk_telemetry_common_channels.h"
#include "common/scssdk_telemetry_common_gameplay_events.h"
#include "common/scssdk_telemetry_truck_common_channels.h"

extern "C" SCSAPI_RESULT scs_telemetry_init(const scs_u32_t version, const scs_telemetry_init_params_t *const params);
extern "C" SCSAPI_VOID scs_telemetry_shutdown(void);

namespace {

struct ChannelReg {
    scs_telemetry_channel_callback_t cb;
    scs_context_t ctx;
    scs_u32_t flags;
};

std::map<scs_event_t, std::pair<scs_telemetry_event_callback_t, scs_context_t>> events;
std::map<std::string, ChannelReg> channels;

SCSAPI_RESULT reg_event(const scs_event_t e, const scs_telemetry_event_callback_t cb, const scs_context_t ctx) {
    events[e] = {cb, ctx};
    return SCS_RESULT_ok;
}
SCSAPI_RESULT unreg_event(const scs_event_t e) {
    events.erase(e);
    return SCS_RESULT_ok;
}
SCSAPI_RESULT reg_channel(const scs_string_t name, const scs_u32_t, const scs_value_type_t, const scs_u32_t flags,
                          const scs_telemetry_channel_callback_t cb, const scs_context_t ctx) {
    channels[name] = {cb, ctx, flags};
    return SCS_RESULT_ok;
}
SCSAPI_RESULT unreg_channel(const scs_string_t name, const scs_u32_t, const scs_value_type_t) {
    channels.erase(name);
    return SCS_RESULT_ok;
}
SCSAPI_VOID game_log(const scs_log_type_t, const scs_string_t msg) { std::printf("game log: %s\n", msg); }

void fire(scs_event_t e, const void *info) {
    auto it = events.find(e);
    if (it != events.end()) it->second.first(e, info, it->second.second);
}

void channel(const char *name, const scs_value_t *v) {
    auto it = channels.find(name);
    if (it != channels.end()) it->second.cb(name, SCS_U32_NIL, v, it->second.ctx);
}

scs_named_value_t sv(const char *name, const char *s) {
    scs_named_value_t n{};
    n.name = name;
    n.index = SCS_U32_NIL;
    n.value.type = SCS_VALUE_TYPE_string;
    n.value.value_string.value = s;
    return n;
}
scs_named_value_t i64(const char *name, long long v) {
    scs_named_value_t n{};
    n.name = name;
    n.index = SCS_U32_NIL;
    n.value.type = SCS_VALUE_TYPE_s64;
    n.value.value_s64.value = v;
    return n;
}
scs_named_value_t u64(const char *name, unsigned long long v) {
    scs_named_value_t n{};
    n.name = name;
    n.index = SCS_U32_NIL;
    n.value.type = SCS_VALUE_TYPE_u64;
    n.value.value_u64.value = v;
    return n;
}
scs_named_value_t f32(const char *name, float v) {
    scs_named_value_t n{};
    n.name = name;
    n.index = SCS_U32_NIL;
    n.value.type = SCS_VALUE_TYPE_float;
    n.value.value_float.value = v;
    return n;
}
scs_named_value_t end() { return scs_named_value_t{}; }

scs_timestamp_t sim = 0;
double pos_x = 0.0;
double odometer = 52000.0;  // km; the game sends a float, so keep the sum in double

void frame(double dx) {
    scs_telemetry_frame_start_t fs{};
    sim += 100000;  // 100 ms per frame
    fs.paused_simulation_time = sim;
    fs.simulation_time = sim;
    fs.render_time = sim;
    fire(SCS_TELEMETRY_EVENT_frame_start, &fs);

    pos_x += dx;
    scs_value_t p{};
    p.type = SCS_VALUE_TYPE_dplacement;
    p.value_dplacement.position.x = pos_x;
    p.value_dplacement.position.y = 10.0;
    p.value_dplacement.position.z = -500.0;
    p.value_dplacement.orientation.heading = 0.25f;
    channel(SCS_TELEMETRY_TRUCK_CHANNEL_world_placement, &p);

    scs_value_t s{};
    s.type = SCS_VALUE_TYPE_float;
    s.value_float.value = static_cast<float>(dx * 10.0);
    channel(SCS_TELEMETRY_TRUCK_CHANNEL_speed, &s);

    odometer += dx / 1000.0;
    scs_value_t o{};
    o.type = SCS_VALUE_TYPE_float;
    o.value_float.value = static_cast<float>(odometer);
    channel(SCS_TELEMETRY_TRUCK_CHANNEL_odometer, &o);

    scs_value_t gt{};
    gt.type = SCS_VALUE_TYPE_u32;
    gt.value_u32.value = 600 + static_cast<scs_u32_t>(sim / 60000000);
    channel(SCS_TELEMETRY_CHANNEL_game_time, &gt);

    fire(SCS_TELEMETRY_EVENT_frame_end, nullptr);
}

void gameplay(const char *id, std::vector<scs_named_value_t> attrs) {
    attrs.push_back(end());
    scs_telemetry_gameplay_event_t ev{id, attrs.data()};
    fire(SCS_TELEMETRY_EVENT_gameplay, &ev);
}

}  // namespace

int main() {
    scs_telemetry_init_params_v101_t params{};
    params.common.game_name = "Euro Truck Simulator 2";
    params.common.game_id = "eut2";
    params.common.game_version = SCS_MAKE_VERSION(1, 18);
    params.common.log = game_log;
    params.register_for_event = reg_event;
    params.unregister_from_event = unreg_event;
    params.register_for_channel = reg_channel;
    params.unregister_from_channel = unreg_channel;

    if (scs_telemetry_init(SCS_MAKE_VERSION(2, 0), &params) != SCS_RESULT_unsupported) return 1;
    if (scs_telemetry_init(SCS_TELEMETRY_VERSION_1_01, &params) != SCS_RESULT_ok) return 2;

    std::vector<scs_named_value_t> job = {
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_cargo, "Tractors"),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_cargo_id, "tractors"),
        f32(SCS_TELEMETRY_CONFIG_ATTRIBUTE_cargo_mass, 18000.0f),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_source_city, "Berlin"),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_source_city_id, "berlin"),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_source_company, "Stokes"),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_destination_city, "Praha"),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_destination_city_id, "praha"),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_destination_company, "Tradeaux"),
        u64(SCS_TELEMETRY_CONFIG_ATTRIBUTE_income, 12345),
        sv(SCS_TELEMETRY_CONFIG_ATTRIBUTE_job_market, "cargo_market"),
        end(),
    };
    scs_telemetry_configuration_t job_cfg{SCS_TELEMETRY_CONFIG_job, job.data()};
    fire(SCS_TELEMETRY_EVENT_configuration, &job_cfg);
    fire(SCS_TELEMETRY_EVENT_configuration, &job_cfg);  // duplicate: must be dropped

    std::vector<scs_named_value_t> ctrl = {sv("shifter.type", "arcade"), end()};
    scs_telemetry_configuration_t ctrl_cfg{SCS_TELEMETRY_CONFIG_controls, ctrl.data()};
    fire(SCS_TELEMETRY_EVENT_configuration, &ctrl_cfg);  // not logged

    frame(20.0);  // paused: nothing logged
    fire(SCS_TELEMETRY_EVENT_started, nullptr);

    for (int i = 0; i < 300; ++i) frame(2.0);  // 30 s, 600 m
    gameplay(SCS_TELEMETRY_GAMEPLAY_EVENT_player_tollgate_paid,
             {i64(SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_pay_amount, 25)});
    gameplay(SCS_TELEMETRY_GAMEPLAY_EVENT_player_fined,
             {sv(SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_fine_offence, "speeding_camera"),
              i64(SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_fine_amount, 250)});
    for (int i = 0; i < 400; ++i) frame(0.0);  // 40 s standing: idle keep-alive samples only
    for (int i = 0; i < 200; ++i) frame(2.0);

    fire(SCS_TELEMETRY_EVENT_paused, nullptr);
    for (int i = 0; i < 50; ++i) frame(2.0);  // paused: nothing logged
    fire(SCS_TELEMETRY_EVENT_started, nullptr);

    gameplay(SCS_TELEMETRY_GAMEPLAY_EVENT_job_delivered,
             {i64(SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_revenue, 12345),
              f32(SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_distance_km, 1.0f),
              f32(SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_cargo_damage, 0.02f)});
    std::vector<scs_named_value_t> no_job = {end()};
    scs_telemetry_configuration_t empty_job{SCS_TELEMETRY_CONFIG_job, no_job.data()};
    fire(SCS_TELEMETRY_EVENT_configuration, &empty_job);

    scs_telemetry_shutdown();
    std::printf("harness done\n");
    return 0;
}
