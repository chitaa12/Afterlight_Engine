// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_recording.h"

#include "posedrive_json.h"

#include <cmath>
#include <utility>

namespace AE::PoseDrive {

namespace {

using Json::Value;

constexpr int kSchemaVersion = 1;

struct CallName final {
    RecordedCall call;
    const char* name;
};

constexpr CallName kNames[] = {{RecordedCall::Tick, "tick"},           {RecordedCall::PoseOf, "pose"},      {RecordedCall::Place, "place"},
                               {RecordedCall::PlayClip, "play"},       {RecordedCall::ReleaseClip, "release"}, {RecordedCall::ClipTime, "time"},
                               {RecordedCall::CanRagdoll, "canragdoll"}, {RecordedCall::Ragdoll, "ragdoll"}, {RecordedCall::Interrupt, "interrupt"}};

Value Encode(const RecordedEvent& e) {
    Value a = Value::array();
    a.push_back(RecordedCallName(e.call));
    switch (e.call) {
        case RecordedCall::Tick:
            a.push_back(e.time);
            break;
        case RecordedCall::PoseOf:
            a.push_back(e.character);
            a.push_back(e.result);
            a.push_back(static_cast<double>(e.pose.position.x));
            a.push_back(static_cast<double>(e.pose.position.y));
            a.push_back(static_cast<double>(e.pose.position.z));
            a.push_back(static_cast<double>(e.pose.yaw));
            break;
        case RecordedCall::Place:
            a.push_back(e.character);
            a.push_back(e.result);
            a.push_back(static_cast<double>(e.pose.position.x));
            a.push_back(static_cast<double>(e.pose.position.y));
            a.push_back(static_cast<double>(e.pose.position.z));
            a.push_back(static_cast<double>(e.pose.yaw));
            break;
        case RecordedCall::PlayClip:
            a.push_back(e.character);
            a.push_back(e.result);
            a.push_back(e.clip);
            a.push_back(e.time);
            a.push_back(static_cast<double>(e.rate));
            a.push_back(e.loop);
            a.push_back(static_cast<double>(e.fade));
            break;
        case RecordedCall::ReleaseClip:
            a.push_back(e.character);
            a.push_back(e.result);
            a.push_back(static_cast<double>(e.fade));
            break;
        case RecordedCall::ClipTime:
            a.push_back(e.character);
            a.push_back(e.result);
            a.push_back(e.time);
            break;
        case RecordedCall::CanRagdoll:
            a.push_back(e.result);
            break;
        case RecordedCall::Interrupt:
            a.push_back(e.clip);
            break;
        case RecordedCall::Ragdoll:
            a.push_back(e.character);
            a.push_back(e.result);
            a.push_back(static_cast<double>(e.impulse.x));
            a.push_back(static_cast<double>(e.impulse.y));
            a.push_back(static_cast<double>(e.impulse.z));
            a.push_back(e.time);
            break;
    }
    return a;
}

/// Reads the members of one event array in order, remembering the first thing that is wrong.
class Reader final {
public:
    explicit Reader(const Value& array) : m_array(array) {}
    [[nodiscard]] std::size_t Size() const noexcept {
        return m_array.size();
    }
    [[nodiscard]] bool Ok() const noexcept {
        return m_ok;
    }
    std::string Text() {
        const Value* v = Next();
        if (v == nullptr || !v->is_string()) {
            m_ok = false;
            return {};
        }
        return v->get<std::string>();
    }
    bool Bool() {
        const Value* v = Next();
        if (v == nullptr || !v->is_boolean()) {
            m_ok = false;
            return false;
        }
        return v->get<bool>();
    }
    double Number() {
        const Value* v = Next();
        if (v == nullptr || !v->is_number()) {
            m_ok = false;
            return 0.0;
        }
        const double value = v->get<double>();
        if (!std::isfinite(value)) {
            m_ok = false;
            return 0.0;
        }
        return value;
    }
    float Single() {
        return static_cast<float>(Number());
    }

private:
    const Value* Next() {
        if (m_index >= m_array.size()) {
            m_ok = false;
            return nullptr;
        }
        return &m_array[m_index++];
    }
    const Value& m_array;
    std::size_t m_index = 1U; // member 0 is the call's name
    bool m_ok = true;
};

bool Decode(const Value& a, RecordedEvent& e) {
    if (!a.is_array() || a.empty() || !a[0].is_string()) {
        return false;
    }
    const std::string name = a[0].get<std::string>();
    bool known = false;
    for (const CallName& entry : kNames) {
        if (name == entry.name) {
            e.call = entry.call;
            known = true;
        }
    }
    if (!known) {
        return false;
    }
    Reader r(a);
    std::size_t expected = 0U;
    switch (e.call) {
        case RecordedCall::Tick:
            e.time = r.Number();
            expected = 2U;
            break;
        case RecordedCall::PoseOf:
        case RecordedCall::Place:
            e.character = r.Text();
            e.result = r.Bool();
            e.pose.position = Math::Vector3{r.Single(), r.Single(), r.Single()};
            e.pose.yaw = r.Single();
            expected = 7U;
            break;
        case RecordedCall::PlayClip:
            e.character = r.Text();
            e.result = r.Bool();
            e.clip = r.Text();
            e.time = r.Number();
            e.rate = r.Single();
            e.loop = r.Bool();
            e.fade = r.Single();
            expected = 8U;
            break;
        case RecordedCall::ReleaseClip:
            e.character = r.Text();
            e.result = r.Bool();
            e.fade = r.Single();
            expected = 4U;
            break;
        case RecordedCall::ClipTime:
            e.character = r.Text();
            e.result = r.Bool();
            e.time = r.Number();
            expected = 4U;
            break;
        case RecordedCall::CanRagdoll:
            e.result = r.Bool();
            expected = 2U;
            break;
        case RecordedCall::Interrupt:
            e.clip = r.Text();
            expected = 2U;
            break;
        case RecordedCall::Ragdoll:
            e.character = r.Text();
            e.result = r.Bool();
            e.impulse = Math::Vector3{r.Single(), r.Single(), r.Single()};
            e.time = r.Number();
            expected = 7U;
            break;
    }
    return r.Ok() && r.Size() == expected;
}

} // namespace

const char* RecordedCallName(const RecordedCall call) noexcept {
    for (const CallName& entry : kNames) {
        if (entry.call == call) {
            return entry.name;
        }
    }
    return "unknown";
}

std::string WriteTakedownRecordingJson(const TakedownRecording& recording) {
    Value root = Value::object();
    root["schemaVersion"] = kSchemaVersion;
    root["set"] = recording.set;
    root["row"] = recording.row;
    root["attacker"] = recording.attacker;
    root["victim"] = recording.victim;
    root["startClock"] = recording.startClock;
    root["truncated"] = recording.truncated;
    Value durations = Value::object();
    for (const auto& [clip, duration] : recording.durations) {
        Value entry = Value::array();
        entry.push_back(duration.known);
        entry.push_back(duration.seconds);
        durations[clip] = std::move(entry);
    }
    root["durations"] = std::move(durations);
    Value events = Value::array();
    for (const RecordedEvent& event : recording.events) {
        events.push_back(Encode(event));
    }
    root["events"] = std::move(events);
    return root.dump();
}

RecordingParse ParseTakedownRecording(const std::string_view jsonText, TakedownRecording& out) {
    const auto fail = [](std::string message) { return RecordingParse{false, std::move(message)}; };
    if (jsonText.size() > TakedownRecording::kMaximumBytes + 4096U) {
        return fail("the recording is too large");
    }
    const Value root = Value::parse(jsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return fail("the recording is not a JSON object (a number that is not finite is written as null and cannot be read)");
    }
    if (const Json::Status unknown = Json::RejectUnknownFields(
            root, "", {"schemaVersion", "set", "row", "attacker", "victim", "startClock", "truncated", "durations", "events"})) {
        return fail(unknown->message);
    }
    const auto version = root.find("schemaVersion");
    if (version == root.end() || !version->is_number_integer() || version->get<int>() != kSchemaVersion) {
        return fail("the recording's schemaVersion must be 1");
    }
    TakedownRecording parsed;
    const auto text = [&](const char* key, std::string& into) {
        const auto it = root.find(key);
        if (it == root.end() || !it->is_string()) {
            return false;
        }
        into = it->get<std::string>();
        return true;
    };
    if (!text("set", parsed.set) || !text("row", parsed.row) || !text("attacker", parsed.attacker) || !text("victim", parsed.victim)) {
        return fail("the recording needs the texts set, row, attacker and victim");
    }
    const auto clock = root.find("startClock");
    if (clock == root.end() || !clock->is_number() || !std::isfinite(clock->get<double>()) || clock->get<double>() < 0.0) {
        return fail("startClock must be a number of seconds from 0");
    }
    parsed.startClock = clock->get<double>();
    const auto truncated = root.find("truncated");
    if (truncated == root.end() || !truncated->is_boolean()) {
        return fail("truncated must be true or false");
    }
    parsed.truncated = truncated->get<bool>();
    const auto durations = root.find("durations");
    if (durations == root.end() || !durations->is_object() || durations->size() > 256U) {
        return fail("durations must be an object of at most 256 clips");
    }
    for (auto it = durations->begin(); it != durations->end(); ++it) {
        const Value& entry = it.value();
        if (!entry.is_array() || entry.size() != 2U || !entry[0].is_boolean() || !entry[1].is_number() || !std::isfinite(entry[1].get<double>())) {
            return fail("the duration of \"" + it.key() + "\" must be [known, seconds]");
        }
        parsed.durations[it.key()] = RecordedDuration{entry[1].get<double>(), entry[0].get<bool>()};
    }
    const auto events = root.find("events");
    if (events == root.end() || !events->is_array() || events->size() > TakedownRecording::kMaximumEvents) {
        return fail("events must be a list of at most " + std::to_string(TakedownRecording::kMaximumEvents));
    }
    parsed.events.reserve(events->size());
    for (std::size_t i = 0U; i < events->size(); ++i) {
        RecordedEvent event;
        if (!Decode((*events)[i], event)) {
            return fail("event " + std::to_string(i) + " is not a call of the recording");
        }
        parsed.events.push_back(std::move(event));
    }
    out = std::move(parsed);
    return RecordingParse{true, {}};
}

} // namespace AE::PoseDrive
