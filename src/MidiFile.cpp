#include "MidiFile.hpp"

#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>

namespace onion {
namespace {
struct Reader {
    const uint8_t* data;
    size_t size, at = 0;
    size_t remaining() const { return size - at; }
    bool tag(const char (&name)[5]) const { return remaining() >= 4 && std::memcmp(data + at, name, 4) == 0; }
    uint32_t integer(unsigned length) {
        uint32_t result = 0;
        for (unsigned i = 0; i != length; ++i)
            result = result * 256 + data[at++];
        return result;
    }
    bool variable(uint32_t& result) {
        result = 0;
        for (unsigned i = 0; i < 4 && remaining(); ++i) {
            const auto byte = integer(1);
            result = result * 128 + (byte & 127);
            if (!(byte & 128))
                return true;
        }
        return false;
    }
};
enum class Kind { Up, Down, Pedal, AllOff, Tempo, Meter, Key };
struct Event {
    uint64_t tick;
    Kind kind;
    unsigned channel, a, b;
};
bool readTrack(Reader track, std::vector<Event>& events, uint64_t& end) {
    uint64_t tick = 0;
    unsigned running = 0;
    while (track.remaining()) {
        uint32_t delta = 0;
        if (!track.variable(delta) || !track.remaining())
            return false;
        tick += delta;
        auto status = track.data[track.at];
        if (status & 128)
            ++track.at;
        else if (running)
            status = uint8_t(running);
        else
            return false;
        if (status == 0xff) {
            if (!track.remaining())
                return false;
            const auto type = track.integer(1);
            uint32_t length;
            if (!track.variable(length) || length > track.remaining())
                return false;
            const auto* payload = track.data + track.at;
            if (type == 0x2f)
                break;
            if (type == 0x51 && length == 3) {
                const auto tempo = unsigned(payload[0]) * 65536 + unsigned(payload[1]) * 256 + payload[2];
                if (tempo)
                    events.push_back({tick, Kind::Tempo, 0, tempo, 0});
            } else if (type == 0x58 && length >= 2 && payload[0] > 0 && payload[0] <= 64 && payload[1] < 7) {
                events.push_back({tick, Kind::Meter, 0, payload[0], 1u << payload[1]});
            } else if (type == 0x59 && length == 2 && (payload[0] <= 7 || payload[0] >= 249) && payload[1] <= 1) {
                const int sharps = payload[0] <= 7 ? payload[0] : int(payload[0]) - 256;
                events.push_back({tick, Kind::Key, 0, unsigned((120 + sharps * 7 + payload[1] * 9) % 12), payload[1]});
            }
            track.at += length;
            continue;
        }
        if (status == 0xf0 || status == 0xf7) {
            uint32_t length;
            if (!track.variable(length) || length > track.remaining())
                return false;
            track.at += length;
            running = 0;
            continue;
        }
        if (status >= 0xf0)
            return false;
        running = status;
        const unsigned type = status >> 4, channel = status & 15;
        const unsigned length = type == 0xc || type == 0xd ? 1 : 2;
        if (track.remaining() < length)
            return false;
        const auto a = track.integer(1);
        const auto b = length == 2 ? track.integer(1) : 0;
        if (a > 127 || b > 127)
            return false;
        if (channel == 9)
            continue;
        if (type == 8 || type == 9)
            events.push_back({tick, type == 9 && b ? Kind::Down : Kind::Up, channel, a, b});
        else if (type == 0xb && a == 64)
            events.push_back({tick, Kind::Pedal, channel, b, 0});
        else if (type == 0xb && (a == 120 || a == 123))
            events.push_back({tick, Kind::AllOff, channel, 0, 0});
        if (events.size() > 2000000)
            return false;
    }
    end = std::max(end, tick);
    return true;
}
struct HeldNotes {
    std::array<std::array<unsigned, 128>, 16> count{};
    std::array<std::array<bool, 128>, 16> sustained{};
    std::array<bool, 16> pedal{};
    std::array<unsigned, 128> sounding{};
    void update(const Event& e) {
        auto& held = count[e.channel];
        auto& tail = sustained[e.channel];
        auto& down = pedal[e.channel];
        const auto set = [&](unsigned note, bool before) {
            const bool after = held[note] || tail[note];
            if (before != after)
                sounding[note] = after ? sounding[note] + 1 : sounding[note] - 1;
        };
        if (e.kind == Kind::Down || e.kind == Kind::Up) {
            const bool before = held[e.a] || tail[e.a];
            if (e.kind == Kind::Down) {
                ++held[e.a];
                tail[e.a] = false;
            } else if (held[e.a] && --held[e.a] == 0) {
                tail[e.a] = down;
            }
            set(e.a, before);
        } else if (e.kind == Kind::Pedal || e.kind == Kind::AllOff) {
            down = e.kind == Kind::Pedal && e.a >= 64;
            if (!down)
                for (unsigned note = 0; note < 128; ++note) {
                    const bool before = held[note] || tail[note];
                    if (e.kind == Kind::AllOff)
                        held[note] = 0;
                    tail[note] = false;
                    set(note, before);
                }
        }
    }
    PitchEvidence evidence() const {
        PitchEvidence frame;
        for (unsigned note = 0; note < sounding.size(); ++note) {
            if (!sounding[note])
                continue;
            frame.chroma[note % 12] = 1;
            if (frame.bass < 0)
                frame.bass = int(note % 12);
        }
        frame.notes = int(std::accumulate(frame.chroma.begin(), frame.chroma.end(), 0.f));
        if (frame.notes) {
            for (auto& weight : frame.chroma)
                weight /= frame.notes;
            frame.melody = frame.chroma;
            frame.level = .10f;
            frame.quality = 1;
            frame.anchor = frame.bass;
        }
        return frame;
    }
};
struct TempoStamp { double at, bpm; };
double dominantTempo(const std::vector<TempoStamp>& stamps, double start, double end) {
    // Group time spent at the same tempo even when separate markers repeat it.
    std::vector<std::pair<double, double>> durations;
    for (size_t i = 0; i < stamps.size() && stamps[i].at < end; ++i) {
        const double next = i + 1 < stamps.size() ? stamps[i + 1].at : end;
        const double duration = std::min(end, next) - std::max(start, stamps[i].at);
        if (duration > 0)
            durations.emplace_back(stamps[i].bpm, duration);
    }
    std::sort(durations.begin(), durations.end());
    double best = 0, longest = 0;
    for (size_t i = 0; i < durations.size();) {
        const double bpm = durations[i].first;
        double total = 0;
        do total += durations[i++].second; while (i < durations.size() && durations[i].first == bpm);
        if (total > longest) {
            longest = total;
            best = bpm;
        }
    }
    return best > 0 ? best : stamps.front().bpm;
}
} // namespace

bool MidiFile::supports(const std::filesystem::path& path) {
    auto extension = path.extension().u8string();
    for (char& c : extension)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return extension == ".mid" || extension == ".midi";
}

bool MidiFile::analyze(const std::filesystem::path& path, uint64_t generation, Snapshot& output) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = in ? std::streamoff(in.tellg()) : -1;
    if (size < 14 || size > 64 * 1024 * 1024)
        return false;
    std::vector<uint8_t> storage(static_cast<size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(storage.data()), size))
        return false;
    Reader reader{storage.data(), storage.size()};
    if (!reader.tag("MThd"))
        return false;
    reader.at = 4;
    const auto header = reader.integer(4);
    if (header < 6 || header > reader.remaining())
        return false;
    const unsigned format = reader.integer(2), tracks = reader.integer(2), division = reader.integer(2);
    const bool smpte = (division & 32768) != 0;
    const unsigned fps = 256 - (division >> 8);
    if (format > 1 || !tracks || (format == 0 && tracks != 1) || !division ||
        (smpte && (!(division & 255) || (fps != 24 && fps != 25 && fps != 29 && fps != 30))))
        return false;
    reader.at = 8 + header;
    std::vector<Event> events;
    uint64_t lastTick = 0;
    for (unsigned i = 0; i < tracks; ++i) {
        if (reader.remaining() < 8 || !reader.tag("MTrk"))
            return false;
        reader.at += 4;
        const auto length = reader.integer(4);
        if (length > reader.remaining() ||
            !readTrack({reader.data + reader.at, length}, events, lastTick))
            return false;
        reader.at += length;
    }
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
    HeldNotes held;
    KeyTracker key;
    std::vector<TempoStamp> tempos{{0, 120}};
    Estimate authoredKey;
    uint64_t tick = 0;
    double seconds = 0, quarterSeconds = .5;
    const double frameSeconds = smpte ? 1. / ((fps == 29 ? 30000. / 1001 : double(fps)) * (division & 255)) : 0;
    PitchEvidence current;
    const auto extend = [&](double next) {
        if (next - seconds > 12 * 3600 || next > 24 * 3600)
            return false;
        if (next > seconds) {
            const auto frames = unsigned(std::clamp(std::round((next - seconds) / .046), 1., 1500.));
            for (unsigned i = 0; i < frames; ++i)
                key.add(current);
        }
        seconds = next;
        return true;
    };
    for (size_t i = 0; i < events.size();) {
        const auto at = events[i].tick;
        if (!extend(seconds + (at - tick) * (smpte ? frameSeconds : quarterSeconds / division)))
            return false;
        tick = at;
        do {
            const auto& e = events[i++];
            if (e.kind == Kind::Tempo) {
                quarterSeconds = e.a / 1e6;
                tempos.push_back({seconds, 60. / quarterSeconds});
            } else if (e.kind == Kind::Key) {
                authoredKey = {int(e.a), e.b != 0, 1};
            } else {
                held.update(e);
            }
        } while (i < events.size() && events[i].tick == at);
        current = held.evidence();
    }
    if (!extend(seconds + (lastTick - tick) * (smpte ? frameSeconds : quarterSeconds / division)))
        return false;
    output = {};
    output.generation = generation;
    output.stage = Stage::Held;
    output.seconds = seconds;
    output.session = {float(dominantTempo(tempos, 0, seconds)), 1};
    output.scale = authoredKey.root >= 0 ? authoredKey : key.result();
    return true;
}
} // namespace onion
