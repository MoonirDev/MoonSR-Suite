// QuickTime PNG or AVC video (no B frames). One contiguous chunk, with a 64-bit offset and
// extended mdat size because even a short 1080p clip can exceed 4 GiB.
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace moonsr {
class LosslessMovie {
    std::ofstream file_;
    std::vector<uint32_t> times_;
    std::vector<uint32_t> sizes_;
    uint32_t width_, height_;
    std::vector<uint8_t> sps_, pps_, sample_;
    std::vector<uint32_t> sync_;

    // NVENC emits Annex B. AVC sample entries need length-prefixed NAL units
    // and a separate decoder configuration containing the parameter sets.
    static size_t Prefix(const uint8_t* p, size_t n, size_t i) {
        for (; i + 2 < n; ++i)
            if (!p[i] && !p[i + 1] && p[i + 2] == 1) return i;
        return n;
    }

    void number(uint64_t value, int bytes = 4) {
        while (bytes) file_.put(static_cast<char>(value >> (8 * --bytes)));
    }
    void zeros(int n) { while (n--) file_.put(0); }
    void tag(const char* id) { file_.write(id, 4); }
    std::streampos box(const char* id) {
        auto start = file_.tellp();
        number(0);
        tag(id);
        return start;
    }
    void end(std::streampos start) {
        auto pos = file_.tellp();
        file_.seekp(start);
        number(static_cast<uint64_t>(pos - start));
        file_.seekp(pos);
    }
    void matrix() {
        number(65536); zeros(12); number(65536); zeros(12); number(0x40000000);
    }

public:
    bool AppendAvc(const std::filesystem::path& path, uint32_t w, uint32_t h,
                   const uint8_t* data, size_t size, uint32_t us) {
        sample_.clear();
        bool idr = false;
        for (size_t i = Prefix(data, size, 0); i < size;) {
            const size_t begin = i + 3;
            i = Prefix(data, size, begin);
            size_t end = i;
            while (end > begin && data[end - 1] == 0) --end;
            if (begin >= end) return false;
            const int type = data[begin] & 31;
            if (type == 7 || type == 8) {
                if (end - begin > 65535) return false;
                (type == 7 ? sps_ : pps_).assign(data + begin, data + end);
                continue;
            }
            if (type == 5) idr = true;
            for (int shift = 24; shift >= 0; shift -= 8)
                sample_.push_back(static_cast<uint8_t>((end - begin) >> shift));
            sample_.insert(sample_.end(), data + begin, data + end);
        }
        if (sps_.size() < 4 || pps_.empty() || sample_.empty() || (times_.empty() && !idr)) return false;
        if (idr) sync_.push_back(static_cast<uint32_t>(times_.size() + 1));
        return Append(path, w, h, sample_.data(), static_cast<uint32_t>(sample_.size()), us);
    }

    bool Append(const std::filesystem::path& path, uint32_t w, uint32_t h,
                const void* payload, uint32_t size, uint32_t us) {
        if (times_.empty()) {
            width_ = w;
            height_ = h;
            file_.open(path, std::ios::binary);
            const char* brand = path.extension() == L".mp4" ? "isom" : "qt  ";
            number(20); tag("ftyp"); tag(brand); number(0); tag(brand);
            number(1); tag("mdat"); number(0, 8);
            us = 0;
        } else if (us <= times_.back()) {
            us = times_.back() + 1;
        }
        if (w != width_ || h != height_ || !file_) return false;
        times_.push_back(us);
        sizes_.push_back(size);
        file_.write(static_cast<const char*>(payload), size);
        return file_.good();
    }

    bool Finish(uint32_t duration) {
        if (times_.empty()) return false;
        // A stop immediately after capture may round to the same microsecond.
        if (duration <= times_.back()) duration = times_.back() + 1;
        const auto count = static_cast<uint32_t>(times_.size());
        const auto tail = file_.tellp();
        file_.seekp(28);
        number(static_cast<uint64_t>(tail - std::streampos(20)), 8);
        file_.seekp(tail);
        auto moov = box("moov");
        auto mvhd = box("mvhd");
        zeros(12); number(1000000); number(duration); number(65536);
        zeros(12); matrix(); zeros(24); number(2);
        end(mvhd);
        auto trak = box("trak");
        auto tkhd = box("tkhd");
        number(7); zeros(8); number(1); number(0); number(duration);
        zeros(16); matrix(); number(width_ << 16); number(height_ << 16);
        end(tkhd);
        auto mdia = box("mdia");
        auto mdhd = box("mdhd");
        zeros(12); number(1000000); number(duration); zeros(4);
        end(mdhd);
        auto handler = [this](const char* type, const char* subtype) {
            auto h = box("hdlr");
            number(0); tag(type); tag(subtype); zeros(13);
            end(h);
        };
        handler("mhlr", "vide");
        auto minf = box("minf");
        number(20); tag("vmhd"); number(1); zeros(8);
        handler("dhlr", "alis");
        auto dinf = box("dinf");
        number(28); tag("dref"); number(0); number(1);
        number(12); tag("alis"); number(1);
        end(dinf);
        auto stbl = box("stbl");
        auto stsd = box("stsd");
        number(0); number(1);
        auto entry = box(sps_.empty() ? "png " : "avc1"); zeros(6); number(1, 2); zeros(16);
        number(width_, 2); number(height_, 2); number(72 << 16); number(72 << 16);
        number(0); number(1, 2); zeros(32); number(24, 2); number(65535, 2);
        if (!sps_.empty()) {
            auto avcc = box("avcC");
            number(1, 1); number(sps_[1], 1); number(sps_[2], 1); number(sps_[3], 1);
            number(0xffe1, 2);
            number(sps_.size(), 2);
            file_.write(reinterpret_cast<const char*>(sps_.data()), sps_.size());
            number(1, 1); number(pps_.size(), 2);
            file_.write(reinterpret_cast<const char*>(pps_.data()), pps_.size());
            end(avcc);
        }
        end(entry);
        end(stsd);
        if (!sync_.empty()) {
            auto stss = box("stss");
            number(0); number(sync_.size());
            for (auto index : sync_) number(index);
            end(stss);
        }
        auto stts = box("stts");
        number(0); number(count);
        times_.push_back(duration);
        for (uint32_t i = 0; i < count; ++i) {
            number(1); number(times_[i + 1] - times_[i]);
        }
        end(stts);
        number(28); tag("stsc"); number(0); number(1); number(1); number(count); number(1);
        auto stsz = box("stsz");
        number(0); number(0); number(count);
        for (auto size : sizes_) number(size);
        end(stsz);
        number(24); tag("co64"); number(0); number(1); number(36, 8);
        end(stbl); end(minf); end(mdia); end(trak); end(moov);
        file_.close();
        times_.clear();
        sizes_.clear();
        sps_.clear(); pps_.clear(); sync_.clear();
        return file_.good();
    }
};
} // namespace moonsr
