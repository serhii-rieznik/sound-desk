#pragma once

#include "AudioTypes.h"

#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sounddesk {

struct MediaFileStamp {
    uint64_t volume;
    std::array<uint8_t, 16> id;
    int64_t write_time;
    int64_t change_time;
    int64_t size;

    bool operator==(const MediaFileStamp&) const = default;
};

std::optional<MediaFileStamp> media_file_stamp(const std::wstring& path);

struct Mp3SeekIndex {
    struct Point {
        int64_t timestamp;
        int64_t offset;
    };

    MediaFileStamp file;
    int time_base_num;
    int time_base_den;
    std::vector<Point> points;
};

class Decoder {
public:
    Decoder(const std::wstring& path, const std::atomic_bool& canceled, double position);
    Decoder(const std::wstring& path, const std::atomic_bool& canceled, double position, const Mp3SeekIndex* seek_index);
    ~Decoder();

    const MediaInfo& info() const;
    std::optional<MediaFileStamp> file_stamp() const;
    void rewind();
    std::span<const StereoFrame> read();
    std::shared_ptr<const Mp3SeekIndex> mp3_seek_index(const MediaFileStamp& file) const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

}
