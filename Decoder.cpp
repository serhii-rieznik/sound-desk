#include "Decoder.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

namespace sounddesk {
namespace {

void check(int result, const char* operation) {
    if (result >= 0) {
        return;
    }
    char message[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(result, message, sizeof(message));
    throw std::runtime_error(std::string(operation) + ": " + message);
}

std::wstring wide(const char* text) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (size <= 1) {
        return {};
    }
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), size);
    result.pop_back();
    return result;
}

int reject_nested_input(AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**) {
    return AVERROR(EACCES);
}

std::optional<MediaFileStamp> stamp_for_handle(HANDLE file) {
    FILE_ID_INFO identity{};
    FILE_BASIC_INFO basic{};
    LARGE_INTEGER size{};
    if ((GetFileInformationByHandleEx(file, FileIdInfo, &identity, sizeof(identity)) == FALSE) ||
        (GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) == FALSE) ||
        (GetFileSizeEx(file, &size) == FALSE)) {
        return {};
    }
    MediaFileStamp stamp{identity.VolumeSerialNumber, {}, basic.LastWriteTime.QuadPart,
        basic.ChangeTime.QuadPart, size.QuadPart};
    std::copy_n(identity.FileId.Identifier, stamp.id.size(), stamp.id.begin());
    return stamp;
}

}

std::optional<MediaFileStamp> media_file_stamp(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    const auto stamp = stamp_for_handle(file);
    CloseHandle(file);
    return stamp;
}

struct Decoder::Impl {
    explicit Impl(const std::atomic_bool& canceled) : canceled(canceled) {}

    ~Impl() {
        swr_free(&resampler);
        av_channel_layout_uninit(&input_layout);
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&codec);
        avformat_close_input(&format);
        if (io != nullptr) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
        if (read_complete != nullptr) {
            CloseHandle(read_complete);
        }
    }

    static int read_file(void* opaque, uint8_t* buffer, int size) {
        auto& self = *static_cast<Impl*>(opaque);
        if (self.canceled.load(std::memory_order_relaxed)) {
            return AVERROR_EXIT;
        }
        OVERLAPPED operation{};
        operation.Offset = static_cast<DWORD>(self.file_position);
        operation.OffsetHigh = static_cast<DWORD>(static_cast<uint64_t>(self.file_position) >> 32);
        operation.hEvent = self.read_complete;
        if (ReadFile(self.file, buffer, static_cast<DWORD>(size), nullptr, &operation) == FALSE) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING) {
                return error == ERROR_HANDLE_EOF ? AVERROR_EOF : AVERROR(EIO);
            }
        }

        DWORD bytes = 0;
        while (GetOverlappedResultEx(self.file, &operation, &bytes, 50, FALSE) == FALSE) {
            const DWORD error = GetLastError();
            if (error != WAIT_TIMEOUT) {
                return error == ERROR_HANDLE_EOF ? AVERROR_EOF : AVERROR(EIO);
            }
            if (self.canceled.load(std::memory_order_relaxed)) {
                CancelIoEx(self.file, &operation);
                GetOverlappedResult(self.file, &operation, &bytes, TRUE);
                return AVERROR_EXIT;
            }
        }
        self.file_position += bytes;
        return bytes == 0 ? AVERROR_EOF : static_cast<int>(bytes);
    }

    static int64_t seek_file(void* opaque, int64_t offset, int mode) {
        auto& self = *static_cast<Impl*>(opaque);
        if (self.canceled.load(std::memory_order_relaxed)) {
            return AVERROR_EXIT;
        }
        LARGE_INTEGER size{};
        if ((mode & AVSEEK_SIZE) != 0) {
            return GetFileSizeEx(self.file, &size) ? size.QuadPart : AVERROR(EIO);
        }
        mode &= ~AVSEEK_FORCE;
        if ((mode < SEEK_SET) || (mode > SEEK_END)) {
            return AVERROR(EINVAL);
        }
        if ((mode == SEEK_END) && (GetFileSizeEx(self.file, &size) == FALSE)) {
            return AVERROR(EIO);
        }
        const int64_t base = mode == SEEK_CUR ? self.file_position : size.QuadPart;
        if ((offset < -base) || (offset > (std::numeric_limits<int64_t>::max() - base))) {
            return AVERROR(EINVAL);
        }
        self.file_position = base + offset;
        return self.file_position;
    }

    static int interrupt(void* opaque) {
        return static_cast<Impl*>(opaque)->canceled.load(std::memory_order_relaxed);
    }

    bool is_raw_mp3() const {
        return (stream->codecpar->codec_id == AV_CODEC_ID_MP3) && (std::string_view(format->iformat->name) == "mp3");
    }

    std::shared_ptr<const Mp3SeekIndex> mp3_seek_index(const MediaFileStamp& expected) const {
        const int count = avformat_index_get_entries_count(stream);
        if ((is_raw_mp3() == false) || (count < 2) || (stamp_for_handle(file) != expected)) {
            return {};
        }
        constexpr int max_points = 2048;
        const int step = 1 + (count - 1) / max_points;
        auto index = std::make_shared<Mp3SeekIndex>(Mp3SeekIndex{expected, stream->time_base.num, stream->time_base.den, {}});
        index->points.reserve(1 + (count - 1) / step);
        for (int i = 0; i < count; i += step) {
            const auto* entry = avformat_index_get_entry(stream, i);
            if ((entry == nullptr) || ((entry->flags & AVINDEX_KEYFRAME) == 0) ||
                (entry->timestamp == AV_NOPTS_VALUE) || (entry->pos < 0) || (entry->pos >= expected.size)) {
                continue;
            }
            index->points.push_back({entry->timestamp, entry->pos});
        }
        return index->points.empty() ? nullptr : index;
    }

    void seed_mp3_seek(const Mp3SeekIndex* index, int64_t timestamp) const {
        if ((index == nullptr) || (is_raw_mp3() == false) ||
            (stream->time_base.num != index->time_base_num) || (stream->time_base.den != index->time_base_den)) {
            return;
        }
        const auto next = std::upper_bound(index->points.begin(), index->points.end(), timestamp,
            [](int64_t target, const Mp3SeekIndex::Point& point) { return target < point.timestamp; });
        if (next == index->points.begin()) {
            return;
        }
        const auto& point = *(next - 1);
        const auto* existing = avformat_index_get_entry_from_timestamp(stream, timestamp, AVSEEK_FLAG_BACKWARD);
        if (((existing == nullptr) || (existing->timestamp < point.timestamp)) && (stamp_for_handle(file) == index->file)) {
            // Seeding only the preceding packet lets FFmpeg refine the exact seek from that packet.
            av_add_index_entry(stream, point.offset, point.timestamp, 0, 0, AVINDEX_KEYFRAME);
        }
    }

    void open(const std::wstring& path, double position, const Mp3SeekIndex* seek_index) {
        if (canceled.load(std::memory_order_relaxed)) {
            check(AVERROR_EXIT, "Opening canceled");
        }
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            throw std::system_error(GetLastError(), std::system_category(), "Could not open the file");
        }
        if (GetFileType(file) != FILE_TYPE_DISK) {
            throw std::runtime_error("Select a media file on disk");
        }
        filename = std::filesystem::path(path).filename();
        initialize(position, seek_index);
    }

    void initialize(double position, const Mp3SeekIndex* seek_index) {
        read_complete = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (read_complete == nullptr) {
            throw std::system_error(GetLastError(), std::system_category(), "Could not create the file read event");
        }

        constexpr int io_size = 64 * 1024;
        auto* buffer = static_cast<uint8_t*>(av_malloc(io_size));
        if (buffer == nullptr) {
            throw std::bad_alloc();
        }
        io = avio_alloc_context(buffer, io_size, 0, this, read_file, nullptr, seek_file);
        if (io == nullptr) {
            av_free(buffer);
            throw std::bad_alloc();
        }
        format = avformat_alloc_context();
        if (format == nullptr) {
            throw std::bad_alloc();
        }
        format->pb = io;
        format->flags |= AVFMT_FLAG_CUSTOM_IO;
        format->io_open = reject_nested_input;
        format->interrupt_callback = {interrupt, this};
        const auto name = filename.u8string();
        check(avformat_open_input(&format, reinterpret_cast<const char*>(name.c_str()), nullptr, nullptr),
            "Could not identify the audio file");
        check(avformat_find_stream_info(format, nullptr), "Could not read the file's streams");

        const AVCodec* decoder = nullptr;
        stream_index = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
        check(stream_index, "No supported audio track");
        stream = format->streams[stream_index];
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            if (format->streams[i] != stream) {
                format->streams[i]->discard = AVDISCARD_ALL;
            }
        }
        codec = avcodec_alloc_context3(decoder);
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if ((codec == nullptr) || (packet == nullptr) || (frame == nullptr)) {
            throw std::bad_alloc();
        }
        check(avcodec_parameters_to_context(codec, stream->codecpar), "Could not configure the audio decoder");
        check(avcodec_open2(codec, decoder, nullptr), "Could not start the audio decoder");

        const auto* title = av_dict_get(stream->metadata, "title", nullptr, 0);
        if (title == nullptr) {
            title = av_dict_get(format->metadata, "title", nullptr, 0);
        }
        if (title != nullptr) {
            info.title = wide(title->value);
        }
        if (info.title.empty()) {
            info.title = filename.wstring();
        }
        info.codec = wide(avcodec_get_name(codec->codec_id));
        info.sampling_rate = codec->sample_rate;
        info.channels = codec->ch_layout.nb_channels;
        if (stream->duration > 0) {
            info.duration = stream->duration * av_q2d(stream->time_base);
        } else if (format->duration > 0) {
            info.duration = static_cast<double>(format->duration) / AV_TIME_BASE;
        }

        if (position > 0) {
            stream_start = stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time;
            // Rebuild the MP3 bit reservoir and the overlap/filter history used by AAC and Layer II.
            const auto id = codec->codec_id;
            const double preroll = ((id == AV_CODEC_ID_MP3) || (id == AV_CODEC_ID_MP2) || (id == AV_CODEC_ID_AAC))
                ? 0.25 : 0.;
            if (position > preroll) {
                const auto time = static_cast<int64_t>((position - preroll) / av_q2d(stream->time_base));
                if (seek_index != nullptr) {
                    seed_mp3_seek(seek_index, stream_start + time);
                }
                check(av_seek_frame(format, stream_index, stream_start + time, AVSEEK_FLAG_BACKWARD),
                    "Could not seek in this file");
            }
            seek_target = position;
        }
    }

    std::span<const StereoFrame> convert(const AVFrame& input) {
        const int channels = input.ch_layout.nb_channels;
        if ((channels <= 0) || (input.sample_rate <= 0)) {
            throw std::runtime_error("Invalid sample rate or channel layout");
        }
        if ((resampler == nullptr) || (sample_rate != input.sample_rate) || (sample_format != input.format) ||
            (av_channel_layout_compare(&input_layout, &input.ch_layout) != 0)) {
            swr_free(&resampler);
            av_channel_layout_uninit(&input_layout);
            check(av_channel_layout_copy(&input_layout, &input.ch_layout), "Could not copy the channel layout");
            AVChannelLayout source{};
            av_channel_layout_default(&source, channels);
            const auto* layout = input_layout.order == AV_CHANNEL_ORDER_UNSPEC ? &source : &input_layout;
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            const int result = swr_alloc_set_opts2(&resampler, &stereo, AV_SAMPLE_FMT_FLT, output_rate,
                layout, static_cast<AVSampleFormat>(input.format), input.sample_rate, 0, nullptr);
            av_channel_layout_uninit(&source);
            check(result, "Could not configure sample conversion");
            check(swr_init(resampler), "Could not start sample conversion");
            sample_rate = input.sample_rate;
            sample_format = input.format;
        }

        size_t skip = 0;
        if (seek_target > 0) {
            if (input.best_effort_timestamp != AV_NOPTS_VALUE) {
                const double time = (input.best_effort_timestamp - stream_start) * av_q2d(stream->time_base);
                // Output for this frame starts at the audio still buffered by the resampler.
                const double remaining = (seek_target - time) * output_rate + swr_get_delay(resampler, output_rate);
                skip = static_cast<size_t>(std::clamp(std::round(remaining), 0., static_cast<double>(std::numeric_limits<int>::max())));
            } else {
                seek_target = 0;
            }
        }
        const auto samples = resample(const_cast<const uint8_t**>(input.extended_data), input.nb_samples);
        if (skip < samples.size()) {
            seek_target = 0;
            seek_skip_remaining = 0;
            return samples.subspan(skip);
        }
        seek_skip_remaining = skip - samples.size();
        return {};
    }

    std::span<const StereoFrame> resample(const uint8_t** input, int count) {
        if (resampler == nullptr) {
            return {};
        }
        const int capacity = swr_get_out_samples(resampler, count);
        check(capacity, "Could not prepare sample conversion");
        output.resize(capacity);
        auto* bytes = reinterpret_cast<uint8_t*>(output.data());
        const int converted = swr_convert(resampler, &bytes, capacity, input, count);
        check(converted, "Could not convert audio samples");
        return {output.data(), static_cast<size_t>(converted)};
    }

    std::span<const StereoFrame> read() {
        while (canceled.load(std::memory_order_relaxed) == false) {
            const int result = avcodec_receive_frame(codec, frame);
            if (result == AVERROR_EOF) {
                const auto samples = resample(nullptr, 0);
                const size_t skip = std::min(seek_skip_remaining, samples.size());
                seek_skip_remaining -= skip;
                return samples.subspan(skip);
            }
            if (result != AVERROR(EAGAIN)) {
                check(result, "Could not decode audio");
                const auto samples = convert(*frame);
                av_frame_unref(frame);
                if (samples.empty() == false) {
                    return samples;
                }
                continue;
            }

            int packet_result;
            do {
                av_packet_unref(packet);
                packet_result = av_read_frame(format, packet);
            } while ((packet_result >= 0) && (packet->stream_index != stream_index));
            if (packet_result == AVERROR_EOF) {
                check(avcodec_send_packet(codec, nullptr), "Could not finish decoding audio");
                continue;
            }
            check(packet_result, "Could not read audio data");
            check(avcodec_send_packet(codec, packet), "Could not submit audio data to the decoder");
            av_packet_unref(packet);
        }
        return {};
    }

    const std::atomic_bool& canceled;
    std::filesystem::path filename;
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE read_complete = nullptr;
    int64_t file_position = 0;
    AVIOContext* io = nullptr;
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    SwrContext* resampler = nullptr;
    AVChannelLayout input_layout{};
    AVStream* stream = nullptr;
    int stream_index = -1;
    int sample_rate = 0;
    int sample_format = -1;
    int64_t stream_start = 0;
    double seek_target = 0;
    size_t seek_skip_remaining = 0;
    MediaInfo info;
    std::vector<StereoFrame> output;
};

Decoder::Decoder(const std::wstring& path, const std::atomic_bool& canceled, double position)
    : Decoder(path, canceled, position, nullptr) {}

Decoder::Decoder(const std::wstring& path, const std::atomic_bool& canceled, double position, const Mp3SeekIndex* seek_index)
    : _impl(std::make_unique<Impl>(canceled)) {
    _impl->open(path, position, seek_index);
}

Decoder::~Decoder() = default;

const MediaInfo& Decoder::info() const { return _impl->info; }

std::optional<MediaFileStamp> Decoder::file_stamp() const { return stamp_for_handle(_impl->file); }

void Decoder::rewind() {
    // Reset codec priming and resampling exactly as on first open, keeping the original file across renames.
    auto next = std::make_unique<Impl>(_impl->canceled);
    next->file = std::exchange(_impl->file, INVALID_HANDLE_VALUE);
    next->filename = std::move(_impl->filename);
    _impl = std::move(next);
    _impl->initialize(0, nullptr);
}

std::span<const StereoFrame> Decoder::read() { return _impl->read(); }
std::shared_ptr<const Mp3SeekIndex> Decoder::mp3_seek_index(const MediaFileStamp& file) const {
    return _impl->mp3_seek_index(file);
}

}
