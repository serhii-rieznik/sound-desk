#include "Editor.h"
#include "Decoder.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>

#include <signalsmith-stretch.h>
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include <dr_wav.h>

namespace sounddesk {
namespace {

constexpr size_t block_size = 8192;

bool same_audio(const MediaFileStamp& original, const std::optional<MediaFileStamp>& current) {
    // Hydrating a cloud placeholder can update the metadata change time without rewriting the audio.
    return current && (current->volume == original.volume) && (current->id == original.id) &&
        (current->write_time == original.write_time) && (current->size == original.size);
}

void check_cancel(const std::atomic_bool& canceled) {
    if (canceled.load(std::memory_order_relaxed)) {
        throw std::runtime_error("Canceled");
    }
}

std::filesystem::path temporary_path(const std::filesystem::path& directory) {
    GUID id{};
    wchar_t text[39]{};
    if (FAILED(CoCreateGuid(&id)) || (StringFromGUID2(id, text, 39) == 0)) {
        throw std::runtime_error("Could not create a temporary file name.");
    }
    return directory / (std::wstring(L"SoundDesk-") + text + L".tmp");
}

struct File {
    explicit File(const std::filesystem::path& path, DWORD flags)
        : handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, flags, nullptr)) {
        if (handle == INVALID_HANDLE_VALUE) {
            throw std::runtime_error("Could not create the audio file. Check permissions and free space.");
        }
    }

    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { close(); }

    void close() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    void write(std::span<const StereoFrame> samples) {
        DWORD written = 0;
        if ((WriteFile(handle, samples.data(), static_cast<DWORD>(samples.size_bytes()), &written, nullptr) == FALSE) ||
            (written != samples.size_bytes())) {
            throw std::runtime_error("Could not write audio. Check free disk space.");
        }
    }

    HANDLE handle;
};

template<typename Process>
void for_blocks(const Revision& revision, FrameRange range, const std::atomic_bool& canceled, Process process) {
    std::array<StereoFrame, block_size> buffer;
    while (range.first < range.end) {
        check_cancel(canceled);
        const auto block = std::span(buffer).first(std::min(block_size, range.size()));
        revision.read(range.first, block);
        process(block);
        range.first += block.size();
    }
}

}

class Revision::Cache : public File {
public:
    Cache() : File(temporary_path(std::filesystem::temp_directory_path()), FILE_FLAG_DELETE_ON_CLOSE) {}

    void read(uint64_t frame, std::span<StereoFrame> samples) const {
        // Explicit offsets let playback and export share the same synchronous file handle.
        const uint64_t position = frame * sizeof(StereoFrame);
        OVERLAPPED offset{};
        offset.Offset = static_cast<DWORD>(position);
        offset.OffsetHigh = static_cast<DWORD>(position >> 32);
        DWORD count = 0;
        if ((ReadFile(handle, samples.data(), static_cast<DWORD>(samples.size_bytes()), &count, &offset) == FALSE) ||
            (count != samples.size_bytes())) {
            throw std::runtime_error("Could not read the temporary audio file.");
        }
    }
};

RevisionPtr Revision::open(const std::wstring& path, std::shared_ptr<const WaveformData> waveform,
    const std::atomic_bool& canceled) {
    check_cancel(canceled);
    Decoder decoder(path, canceled, 0);
    if ((waveform == nullptr) || (waveform->complete == false) || (waveform->frames == 0) ||
        (waveform->source == nullptr) || (same_audio(*waveform->source, decoder.file_stamp()) == false)) {
        throw std::runtime_error("The source changed. Reopen the track to edit it.");
    }
    auto cache = std::make_shared<Cache>();
    uint64_t frames = 0;
    for (;;) {
        const auto samples = decoder.read();
        check_cancel(canceled);
        if (samples.empty()) {
            break;
        }
        for (const auto& frame : samples) {
            if ((std::isfinite(frame.left) == false) || (std::isfinite(frame.right) == false)) {
                throw std::runtime_error("Invalid audio samples in this file.");
            }
        }
        cache->write(samples);
        frames += samples.size();
    }
    const auto source = decoder.file_stamp();
    if ((waveform->frames != frames) || (same_audio(*waveform->source, source) == false) ||
        (same_audio(*waveform->source, media_file_stamp(path)) == false)) {
        throw std::runtime_error("The source changed. Reopen the track to edit it.");
    }
    auto result = std::make_shared<Revision>();
    result->_waveform = std::move(waveform);
    result->_segments.push_back({{0, frames}, std::move(cache), 0, 1});
    if (*source != *result->_waveform->source) {
        result->refresh(result->whole(), canceled);
    }
    return result;
}

void Revision::read(uint64_t first, std::span<StereoFrame> samples) const {
    if ((first > whole().end) || (samples.size() > (whole().end - first))) {
        throw std::out_of_range("Read outside the track.");
    }
    auto segment = std::lower_bound(_segments.begin(), _segments.end(), first,
        [](const Segment& part, uint64_t position) { return part.range.end <= position; });
    while (samples.empty() == false) {
        const auto block = samples.first(std::min(samples.size(), segment->range.end - first));
        segment->cache->read(segment->offset + (first - segment->range.first), block);
        if (segment->gain != 1) {
            for (auto& sample : block) {
                sample.left = static_cast<float>(sample.left * segment->gain);
                sample.right = static_cast<float>(sample.right * segment->gain);
            }
        }
        first += block.size();
        samples = samples.subspan(block.size());
        ++segment;
    }
}

std::shared_ptr<Revision> Revision::split(FrameRange range) const {
    if ((range.first >= range.end) || (range.end > whole().end)) {
        throw std::invalid_argument("Select a nonempty part of the track.");
    }
    auto next = std::make_shared<Revision>(*this);
    for (const auto edge : {range.first, range.end}) {
        for (auto part = next->_segments.begin(); part != next->_segments.end(); ++part) {
            if ((edge > part->range.first) && (edge < part->range.end)) {
                auto tail = *part;
                tail.offset += edge - part->range.first;
                tail.range.first = edge;
                part->range.end = edge;
                next->_segments.insert(part + 1, std::move(tail));
                break;
            }
        }
    }
    return next;
}

void Revision::update_peaks(WaveformData& data, uint64_t offset, FrameRange range, const std::atomic_bool& canceled) const {
    const auto step = data.frames_per_peak;
    uint64_t index = (range.first - offset) / step;
    const auto stop = (range.end - offset + step - 1) / step;
    const FrameRange aligned{offset + index * step, offset + std::min(data.frames, stop * step)};
    uint64_t remaining = 0;
    for_blocks(*this, aligned, canceled, [&](std::span<const StereoFrame> samples) {
        while (samples.empty() == false) {
            if (remaining == 0) {
                data.peaks[index++] = {};
                remaining = step;
            }
            const auto count = std::min(samples.size(), remaining);
            data.peaks[index - 1].include(samples.first(count));
            samples = samples.subspan(count);
            remaining -= count;
        }
    });
}

void Revision::refresh(FrameRange range, const std::atomic_bool& canceled) {
    auto data = std::make_shared<WaveformData>(*_waveform);
    update_peaks(*data, 0, range, canceled);
    _waveform = std::move(data);
}

std::shared_ptr<const WaveformData> Revision::detail(FrameRange view, const std::atomic_bool& canceled) const {
    if ((view.first >= view.end) || (view.end > whole().end)) {
        throw std::invalid_argument("Invalid waveform range.");
    }
    auto data = std::make_shared<WaveformData>();
    data->frames = view.size();
    data->frames_per_peak = (view.size() + block_size - 1) / block_size;
    data->peaks.resize((view.size() + data->frames_per_peak - 1) / data->frames_per_peak);
    update_peaks(*data, view.first, view, canceled);
    return data;
}

FrameRange Revision::preview_range(FrameRange selection, double position) const {
    if (selection.size() == 0) {
        selection = whole();
        selection.first = std::min(selection.end, static_cast<uint64_t>(std::llround(position * output_rate)));
    }
    return {selection.first, std::min(selection.end, selection.first + 8 * output_rate)};
}

RevisionPtr Revision::normalize(FrameRange range, double db, const std::atomic_bool& canceled) const {
    auto next = split(range);
    float peak = 0;
    for_blocks(*this, range, canceled, [&](std::span<const StereoFrame> samples) {
        for (const auto& frame : samples) {
            peak = std::max({peak, std::abs(frame.left), std::abs(frame.right)});
        }
    });
    if (peak == 0) {
        throw std::runtime_error("This range is silent.");
    }
    const double gain = std::pow(10., db / 20) / peak;
    for (auto& part : next->_segments) {
        if ((part.range.first >= range.first) && (part.range.end <= range.end)) {
            part.gain *= gain;
        }
    }
    next->refresh(range, canceled);
    return next;
}

RevisionPtr Revision::pitch(FrameRange range, double semitones, std::optional<FrameRange> preview,
    const std::atomic_bool& canceled) const {
    if ((semitones == 0) || (std::abs(semitones) > 12)) {
        throw std::invalid_argument("Choose a nonzero shift within one octave.");
    }
    const auto changed = preview.value_or(range);
    if ((changed.first < range.first) || (changed.end > range.end) || (range.end > whole().end)) {
        throw std::invalid_argument("Select a nonempty part of the track.");
    }
    auto next = split(changed);
    auto cache = std::make_shared<Cache>();
    signalsmith::stretch::SignalsmithStretch<float> stretch(0);
    stretch.presetDefault(2, output_rate);
    stretch.setTransposeSemitones(static_cast<float>(semitones));

    // Prime the shifter and pad the last block so the output is aligned and exactly as long as the input.
    const auto lead = static_cast<size_t>(stretch.outputSeekLength(1));
    const auto block = std::max(lead, block_size);
    std::vector<StereoFrame> frames(block);
    std::vector<float> channels(4 * block);
    float* input[]{channels.data(), channels.data() + block};
    float* output[]{channels.data() + 2 * block, channels.data() + 3 * block};
    uint64_t cursor = changed.first;
    auto feed = [&](size_t count) {
        const size_t available = std::min(count, range.end - cursor);
        read(cursor, std::span(frames).first(available));
        cursor += available;
        for (size_t i = 0; i < count; ++i) {
            input[0][i] = i < available ? frames[i].left : 0;
            input[1][i] = i < available ? frames[i].right : 0;
        }
    };
    feed(lead);
    stretch.outputSeek(input, static_cast<int>(lead));
    const auto fade = std::min<uint64_t>(output_rate / 200, range.size() / 4);
    // Keep fades at the actual edit boundaries, even when previewing partway through the track.
    for (uint64_t at = changed.first; at < changed.end; at += block_size) {
        check_cancel(canceled);
        const size_t count = std::min(block_size, changed.end - at);
        feed(count);
        stretch.process(input, static_cast<int>(count), output, static_cast<int>(count));
        const bool blend = ((range.first > 0) && ((at - range.first) < fade)) ||
            ((range.end < whole().end) && ((at + count + fade) > range.end));
        const auto samples = std::span(frames).first(count);
        if (blend) {
            read(at, samples);
        }
        for (size_t i = 0; i < count; ++i) {
            StereoFrame wet{output[0][i], output[1][i]};
            if ((std::isfinite(wet.left) == false) || (std::isfinite(wet.right) == false)) {
                throw std::runtime_error("Pitch processing failed.");
            }
            if (blend) {
                const auto before = range.first > 0 ? at - range.first + i : fade;
                const auto after = range.end < whole().end ? range.end - at - i - 1 : fade;
                const float mix = static_cast<float>(std::min({fade, before, after})) / static_cast<float>(fade);
                wet.left = std::lerp(samples[i].left, wet.left, mix);
                wet.right = std::lerp(samples[i].right, wet.right, mix);
            }
            samples[i] = wet;
        }
        cache->write(samples);
    }
    auto& parts = next->_segments;
    const auto first = std::find_if(parts.begin(), parts.end(), [&](const Segment& s) { return s.range.first == changed.first; });
    const auto last = std::find_if(first, parts.end(), [&](const Segment& s) { return s.range.first == changed.end; });
    *first = {changed, std::move(cache), 0, 1};
    parts.erase(first + 1, last);
    next->refresh(changed, canceled);
    return next;
}

void Revision::save(const std::wstring& path, const std::atomic_bool& canceled) const {
    const auto pending = temporary_path(std::filesystem::path(path).parent_path());
    File file(pending, FILE_ATTRIBUTE_NORMAL);
    try {
        drwav wav{};
        const auto format = whole().size() > ((UINT32_MAX - 128) / sizeof(StereoFrame)) ? drwav_container_rf64 : drwav_container_riff;
        const drwav_data_format spec{format, DR_WAVE_FORMAT_IEEE_FLOAT, 2, output_rate, 32};
        const auto write = [](void* handle, const void* data, size_t size) -> size_t {
            DWORD written = 0;
            return WriteFile(handle, data, static_cast<DWORD>(size), &written, nullptr) ? written : 0;
        };
        if (drwav_init_write_sequential_pcm_frames(&wav, &spec, whole().size(), write, file.handle, nullptr) == 0) {
            throw std::runtime_error("Could not write the WAV header.");
        }
        for_blocks(*this, whole(), canceled, [&](std::span<const StereoFrame> samples) {
            if (drwav_write_pcm_frames(&wav, samples.size(), samples.data()) != samples.size()) {
                throw std::runtime_error("Could not write audio. Check free disk space.");
            }
        });
        LARGE_INTEGER size{};
        if ((drwav_uninit(&wav) != DRWAV_SUCCESS) || (GetFileSizeEx(file.handle, &size) == FALSE) ||
            (static_cast<uint64_t>(size.QuadPart) != drwav_target_write_size_bytes(&spec, whole().size(), nullptr, 0)) ||
            (FlushFileBuffers(file.handle) == FALSE)) {
            throw std::runtime_error("Could not finish saving the WAV file.");
        }
        file.close();
        check_cancel(canceled);
        if (MoveFileW(pending.c_str(), path.c_str()) == FALSE) {
            throw std::runtime_error("Could not save this copy. Choose a new file name.");
        }
    } catch (...) {
        file.close();
        DeleteFileW(pending.c_str());
        throw;
    }
}

}
