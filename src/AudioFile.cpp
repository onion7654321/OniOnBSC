#include "AudioFile.hpp"

#define DR_WAV_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_MP3_IMPLEMENTATION
#include "../third_party/dr_libs/dr_wav.h"
#include "../third_party/dr_libs/dr_flac.h"
#include "../third_party/dr_libs/dr_mp3.h"
#define STB_VORBIS_NO_PUSHDATA_API
#include "../third_party/stb/stb_vorbis.c"

#include <cctype>

namespace onion {
namespace {
enum class Format { Unknown, Wave, Ogg, Flac, Mp3 };

Format formatOf(const std::filesystem::path& path) {
    auto extension = path.extension().u8string();
    for (char& c : extension)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    if (extension == ".wav" || extension == ".wave")
        return Format::Wave;
    if (extension == ".ogg" || extension == ".oga")
        return Format::Ogg;
    if (extension == ".flac")
        return Format::Flac;
    if (extension == ".mp3")
        return Format::Mp3;
    return Format::Unknown;
}
}

struct AudioFile::Decoder {
    Format format = Format::Unknown;
    drwav wave{};
    drflac* flac = nullptr;
    drmp3 mp3{};
    stb_vorbis* ogg = nullptr;
    unsigned channels = 0, sampleRate = 0;
    uint64_t length = 0;
    std::vector<float> samples;

    ~Decoder() {
        switch (format) {
        case Format::Wave: drwav_uninit(&wave); break;
        case Format::Ogg: stb_vorbis_close(ogg); break;
        case Format::Flac: drflac_close(flac); break;
        case Format::Mp3: drmp3_uninit(&mp3); break;
        default: break;
        }
    }
};

AudioFile::AudioFile() = default;
AudioFile::~AudioFile() = default;

bool AudioFile::supports(const std::filesystem::path& path) {
    return formatOf(path) != Format::Unknown;
}

bool AudioFile::open(const std::filesystem::path& path) {
    close();
    const auto format = formatOf(path);
    std::error_code error;
    if (format == Format::Unknown || !std::filesystem::is_regular_file(path, error))
        return false;
    auto reader = std::make_unique<Decoder>();
    switch (format) {
    case Format::Ogg: {
       #ifdef _WIN32
        auto* file = _wfopen(path.c_str(), L"rb");
       #else
        auto* file = std::fopen(path.c_str(), "rb");
       #endif
        if (!file)
            return false;
        reader->ogg = stb_vorbis_open_file(file, true, nullptr, nullptr);
        if (!reader->ogg)
            return false;
        const auto info = stb_vorbis_get_info(reader->ogg);
        reader->channels = unsigned(info.channels);
        reader->sampleRate = info.sample_rate;
        reader->length = stb_vorbis_stream_length_in_samples(reader->ogg);
        break;
    }
    case Format::Wave:
       #ifdef _WIN32
        if (!drwav_init_file_w(&reader->wave, path.c_str(), nullptr))
       #else
        if (!drwav_init_file(&reader->wave, path.c_str(), nullptr))
       #endif
            return false;
        reader->channels = reader->wave.channels;
        reader->sampleRate = reader->wave.sampleRate;
        reader->length = reader->wave.totalPCMFrameCount;
        break;
    case Format::Flac:
       #ifdef _WIN32
        reader->flac = drflac_open_file_w(path.c_str(), nullptr);
       #else
        reader->flac = drflac_open_file(path.c_str(), nullptr);
       #endif
        if (!reader->flac)
            return false;
        reader->channels = reader->flac->channels;
        reader->sampleRate = reader->flac->sampleRate;
        reader->length = reader->flac->totalPCMFrameCount;
        break;
    case Format::Mp3:
       #ifdef _WIN32
        if (!drmp3_init_file_w(&reader->mp3, path.c_str(), nullptr))
       #else
        if (!drmp3_init_file(&reader->mp3, path.c_str(), nullptr))
       #endif
            return false;
        reader->channels = reader->mp3.channels;
        reader->sampleRate = reader->mp3.sampleRate;
        if (reader->mp3.totalPCMFrameCount != UINT64_MAX)
            reader->length = drmp3_get_pcm_frame_count(&reader->mp3);
        break;
    default:
        return false;
    }
    reader->format = format;
    if (reader->channels < 1 || reader->channels > 64 || reader->sampleRate < 8000 || reader->sampleRate > 384000)
        return false;
    decoder = std::move(reader);
    return true;
}

void AudioFile::close() { decoder.reset(); }
unsigned AudioFile::rate() const { return decoder ? decoder->sampleRate : 0; }
uint64_t AudioFile::frames() const { return decoder ? decoder->length : 0; }
bool AudioFile::seek(uint64_t frame) {
    if (!decoder || (frames() && frame > frames()))
        return false;
    auto& in = *decoder;
    switch (in.format) {
    case Format::Ogg: return frame <= UINT32_MAX && stb_vorbis_seek(in.ogg, unsigned(frame)) != 0;
    case Format::Wave: return drwav_seek_to_pcm_frame(&in.wave, frame) != 0;
    case Format::Flac: return drflac_seek_to_pcm_frame(in.flac, frame) != 0;
    case Format::Mp3: return drmp3_seek_to_pcm_frame(&in.mp3, frame) != 0;
    default: return false;
    }
}

size_t AudioFile::read(Stereo* output, size_t capacity) {
    if (!decoder)
        return 0;
    auto& in = *decoder;
    in.samples.resize(capacity * in.channels);
    const auto samples = in.samples.data();
    size_t count = 0;
    switch (in.format) {
    case Format::Ogg: count = size_t(stb_vorbis_get_samples_float_interleaved(in.ogg, int(in.channels),
                                                                              samples, int(in.samples.size()))); break;
    case Format::Wave: count = size_t(drwav_read_pcm_frames_f32(&in.wave, capacity, samples)); break;
    case Format::Flac: count = size_t(drflac_read_pcm_frames_f32(in.flac, capacity, samples)); break;
    case Format::Mp3: count = size_t(drmp3_read_pcm_frames_f32(&in.mp3, capacity, samples)); break;
    default: break;
    }
    const auto clean = [](float value) {
        return std::isfinite(value) && std::abs(value) >= 1e-15f ? std::clamp(value, -128.f, 128.f) : 0.f;
    };
    for (size_t i = 0; i < count; ++i) {
        const auto* frame = samples + i * in.channels;
        Stereo value{clean(frame[0]), in.channels == 1 ? clean(frame[0]) : clean(frame[1])};
        if (in.channels > 2) {
            for (unsigned ch = 2; ch < in.channels; ++ch) {
                if (ch % 2)
                    value.right += clean(frame[ch]);
                else
                    value.left += clean(frame[ch]);
            }
            value.left /= (in.channels + 1) / 2;
            value.right /= in.channels / 2;
        }
        output[i] = value;
    }
    return count;
}
} // namespace onion
