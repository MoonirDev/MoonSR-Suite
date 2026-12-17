#pragma once
#include <dxgi.h>
#include <filesystem>
#include <memory>
#include <vector>

namespace moonsr {
// Called only on the recorder worker. A failed first frame can fall back
// to software before any sample is committed to the destination.
class HardwareVideo {
public:
    virtual ~HardwareVideo() = default;
    virtual const char* Name() const = 0;
    virtual bool Append(const std::filesystem::path& path, uint32_t width, uint32_t height,
                        const std::vector<uint8_t>& bgra, uint32_t us) = 0;
    virtual bool Finish(uint32_t durationUs) = 0;
};

std::unique_ptr<HardwareVideo> OpenAmf(IDXGIAdapter* adapter, uint32_t w, uint32_t h);
std::unique_ptr<HardwareVideo> OpenQuickSync(IDXGIAdapter* adapter, uint32_t w, uint32_t h);
} // namespace moonsr
