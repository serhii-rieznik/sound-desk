#pragma once

#include "Waveform.h"

#include <optional>
#include <span>

namespace sounddesk {

struct FrameRange {
    uint64_t first = 0;
    uint64_t end = 0;

    uint64_t size() const { return end - first; }
    bool operator==(const FrameRange&) const = default;
};

class Revision;
using RevisionPtr = std::shared_ptr<const Revision>;

class Revision {
public:
    static RevisionPtr open(const std::wstring& path, std::shared_ptr<const WaveformData> waveform,
        const std::atomic_bool& canceled);

    FrameRange whole() const { return {0, _waveform->frames}; }
    FrameRange preview_range(FrameRange selection, double position) const;
    const std::shared_ptr<const WaveformData>& waveform() const { return _waveform; }
    void read(uint64_t first, std::span<StereoFrame> samples) const;
    std::shared_ptr<const WaveformData> detail(FrameRange view, const std::atomic_bool& canceled) const;
    RevisionPtr normalize(FrameRange range, double db, const std::atomic_bool& canceled) const;
    RevisionPtr pitch(FrameRange range, double semitones, std::optional<FrameRange> preview, const std::atomic_bool& canceled) const;
    void save(const std::wstring& path, const std::atomic_bool& canceled) const;

private:
    class Cache;
    struct Segment {
        FrameRange range;
        std::shared_ptr<const Cache> cache;
        uint64_t offset;
        double gain;
    };

    std::shared_ptr<Revision> split(FrameRange range) const;
    void update_peaks(WaveformData& data, uint64_t offset, FrameRange range, const std::atomic_bool& canceled) const;
    void refresh(FrameRange range, const std::atomic_bool& canceled);

    std::shared_ptr<const WaveformData> _waveform;
    std::vector<Segment> _segments;
};

}
