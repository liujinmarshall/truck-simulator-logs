// Minimal JSON object builder for one JSONL record.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "scssdk_value.h"

namespace trucklog {

inline void append_json_string(std::string &out, const char *s) {
    out += '"';
    if (s) {
        for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s); *p; ++p) {
            const unsigned char c = *p;
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out += buf;
                    } else {
                        out += static_cast<char>(c);  // UTF-8 passes through untouched.
                    }
            }
        }
    }
    out += '"';
}

// Floats from the game carry ~7 significant digits; doubles (world
// coordinates) get more so sub-meter precision survives.
inline void append_number(std::string &out, double v, int precision = 10) {
    if (!std::isfinite(v)) {
        out += "null";
        return;
    }
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.*g", precision, v);
    out += buf;
}

class JsonLine {
public:
    explicit JsonLine(const char *type) {
        buf_ = "{";
        add("type", type);
    }

    JsonLine &add(const char *key, const char *value) {
        key_(key);
        append_json_string(buf_, value);
        return *this;
    }
    JsonLine &add(const char *key, const std::string &value) { return add(key, value.c_str()); }
    JsonLine &add(const char *key, double value, int precision = 10) {
        key_(key);
        append_number(buf_, value, precision);
        return *this;
    }
    JsonLine &add_int(const char *key, long long value) {
        key_(key);
        buf_ += std::to_string(value);
        return *this;
    }
    JsonLine &add_uint(const char *key, unsigned long long value) {
        key_(key);
        buf_ += std::to_string(value);
        return *this;
    }
    JsonLine &add_bool(const char *key, bool value) {
        key_(key);
        buf_ += value ? "true" : "false";
        return *this;
    }
    // Inserts an already serialized JSON value.
    JsonLine &add_raw(const char *key, const std::string &json) {
        key_(key);
        buf_ += json;
        return *this;
    }

    std::string finish() const { return buf_ + "}"; }

private:
    void key_(const char *key) {
        if (buf_.size() > 1) buf_ += ',';
        append_json_string(buf_, key);
        buf_ += ':';
    }
    std::string buf_;
};

// Serializes an SDK value to JSON. Vectors and placements become objects.
inline std::string value_to_json(const scs_value_t &v) {
    std::string out;
    switch (v.type) {
        case SCS_VALUE_TYPE_bool: out = v.value_bool.value ? "true" : "false"; break;
        case SCS_VALUE_TYPE_s32: out = std::to_string(v.value_s32.value); break;
        case SCS_VALUE_TYPE_u32: out = std::to_string(v.value_u32.value); break;
        case SCS_VALUE_TYPE_u64: out = std::to_string(v.value_u64.value); break;
        case SCS_VALUE_TYPE_s64: out = std::to_string(v.value_s64.value); break;
        case SCS_VALUE_TYPE_float: append_number(out, v.value_float.value, 7); break;
        case SCS_VALUE_TYPE_double: append_number(out, v.value_double.value); break;
        case SCS_VALUE_TYPE_string: append_json_string(out, v.value_string.value); break;
        case SCS_VALUE_TYPE_fvector:
            out = "{\"x\":"; append_number(out, v.value_fvector.x);
            out += ",\"y\":"; append_number(out, v.value_fvector.y);
            out += ",\"z\":"; append_number(out, v.value_fvector.z);
            out += "}";
            break;
        case SCS_VALUE_TYPE_dvector:
            out = "{\"x\":"; append_number(out, v.value_dvector.x);
            out += ",\"y\":"; append_number(out, v.value_dvector.y);
            out += ",\"z\":"; append_number(out, v.value_dvector.z);
            out += "}";
            break;
        case SCS_VALUE_TYPE_euler:
            out = "{\"heading\":"; append_number(out, v.value_euler.heading);
            out += ",\"pitch\":"; append_number(out, v.value_euler.pitch);
            out += ",\"roll\":"; append_number(out, v.value_euler.roll);
            out += "}";
            break;
        case SCS_VALUE_TYPE_fplacement:
            out = "{\"x\":"; append_number(out, v.value_fplacement.position.x);
            out += ",\"y\":"; append_number(out, v.value_fplacement.position.y);
            out += ",\"z\":"; append_number(out, v.value_fplacement.position.z);
            out += ",\"heading\":"; append_number(out, v.value_fplacement.orientation.heading);
            out += "}";
            break;
        case SCS_VALUE_TYPE_dplacement:
            out = "{\"x\":"; append_number(out, v.value_dplacement.position.x);
            out += ",\"y\":"; append_number(out, v.value_dplacement.position.y);
            out += ",\"z\":"; append_number(out, v.value_dplacement.position.z);
            out += ",\"heading\":"; append_number(out, v.value_dplacement.orientation.heading);
            out += "}";
            break;
        default: out = "null";
    }
    return out;
}

// Serializes a NULL-terminated attribute array as a JSON object.
// Array-like attributes (index != SCS_U32_NIL) become "name[index]".
inline std::string attributes_to_json(const scs_named_value_t *attrs) {
    std::string out = "{";
    bool first = true;
    for (const scs_named_value_t *a = attrs; a && a->name; ++a) {
        if (!first) out += ',';
        first = false;
        std::string key = a->name;
        if (a->index != SCS_U32_NIL) key += "[" + std::to_string(a->index) + "]";
        append_json_string(out, key.c_str());
        out += ':';
        out += value_to_json(a->value);
    }
    out += "}";
    return out;
}

}  // namespace trucklog
