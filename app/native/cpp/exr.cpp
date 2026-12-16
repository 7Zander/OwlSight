// SPDX-License-Identifier: GPL-3.0-or-later
#include "preview.hpp"
#include <ImfChannelList.h>
#include <ImfCompression.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfInputPart.h>
#include <ImfMultiPartInputFile.h>
#include <ImfPartType.h>
#include <ImfThreading.h>
#include <ImfTiledInputPart.h>
#include <ImfTileDescription.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <filesystem>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace owl {
namespace exr = OPENEXR_IMF_NAMESPACE;
namespace fs = std::filesystem;
namespace {
std::atomic<std::size_t> livePixelBytes{0};
std::string fileKey(const std::string& filename) {
    if (filename.empty() || filename.find('\0') != std::string::npos)
        throw std::runtime_error("文件路径无效。");
    const auto path = fs::u8path(filename);
#ifdef _WIN32
    // Fetch type, size and timestamp together. Follow links using the original
    // filesystem path below, as GetFileAttributesEx reports the link itself.
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr) &&
        !(attr.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_DIRECTORY))) {
        const auto bytes = (std::uint64_t(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow;
        const auto stamp = (std::uint64_t(attr.ftLastWriteTime.dwHighDateTime) << 32) | attr.ftLastWriteTime.dwLowDateTime;
        return Json::array({filename, bytes, stamp}).dump();
    }
#endif
    if (!fs::is_regular_file(path)) throw std::runtime_error("请选择普通 EXR 文件。");
    const auto bytes = fs::file_size(path);
    return Json::array({filename, bytes, fs::last_write_time(path).time_since_epoch().count()}).dump();
}
// OpenEXR can decompress a complete chunk even when the frame buffer only
// requests one layer. Estimate scratch separately from the destination plane.
std::size_t chunkBytes(const exr::Header& header, const Part& part) {
    std::size_t stride = 0;
    for (int type : part.types) stride += type == exr::HALF ? 2 : 4;
    if (header.hasTileDescription()) {
        const auto& tile = header.tileDescription();
        if (!tile.xSize || !tile.ySize || tile.xSize > 16384 || tile.ySize > 16384)
            throw std::runtime_error("EXR 瓦片尺寸无效。");
        return stride * tile.xSize * tile.ySize;
    }
    const int rows = exr::getCompressionNumScanlines(header.compression());
    if (rows < 1) throw std::runtime_error("EXR 压缩方式无效。");
    return stride * part.width * std::min(part.height, rows);
}
int normalThreads() {
    static const int threads = std::clamp<int>(std::thread::hardware_concurrency(),4,16);
    return threads;
}
std::size_t workerScratch(const Part& part) { return 3 * part.chunkBytes; }
int decodeThreads(const Part& part, std::size_t destinationBytes) {
    const int normal = normalThreads();
    // Allow for compressed, unpacked and intermediate data per worker.
    const std::size_t scratch = workerScratch(part);
    if (scratch * normal <= 256 * MiB && destinationBytes <= 256 * MiB) return normal;
    std::size_t budget = 1024 * MiB;
#ifdef _WIN32
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory))
        budget = std::min(memory.ullAvailPhys, memory.ullAvailPageFile) / 4;
#endif
    if (destinationBytes + scratch > budget)
        throw std::runtime_error("当前可用内存不足以解码所选 EXR 图层和数据块。请释放内存后重试。");
    return static_cast<int>(std::min<std::size_t>(normal, (budget - destinationBytes) / scratch));
}
Json window(const IMATH_NAMESPACE::Box2i& box) {
    return {{"xMin",box.min.x},{"yMin",box.min.y},{"xMax",box.max.x},{"yMax",box.max.y}};
}
}
Json Header::metadata() const {
    auto result = Json::array();
    for (const auto& part : parts) result.push_back(part.metadata);
    return result;
}
Plane::~Plane() { livePixelBytes.fetch_sub(byteSize(),std::memory_order_relaxed); }
std::size_t Plane::liveBytes() { return livePixelBytes.load(std::memory_order_relaxed); }
void Plane::allocate(std::size_t samples, Json* timing) {
    const auto previous=byteSize();
    const auto allocateStart=Clock::now();
    if (half) halves.reserve(samples); else floats.reserve(samples);
    if(timing)(*timing)["allocationReserveMs"]=elapsed(allocateStart);
    const auto initializeStart=Clock::now();
    if (half) halves.resize(samples); else floats.resize(samples);
    if(timing)(*timing)["initializationResizeMs"]=elapsed(initializeStart);
    livePixelBytes.fetch_add(byteSize(),std::memory_order_relaxed);
    livePixelBytes.fetch_sub(previous,std::memory_order_relaxed);
}
std::size_t Plane::byteSize() const { return half ? halves.size()*sizeof(IMATH_NAMESPACE::half) : floats.size()*sizeof(float); }
const void* Plane::data() const { return half ? static_cast<const void*>(halves.data()) : static_cast<const void*>(floats.data()); }
void* Plane::data() { return half ? static_cast<void*>(halves.data()) : static_cast<void*>(floats.data()); }
float Plane::value(std::size_t index) const { return half ? static_cast<float>(halves[index]) : floats[index]; }
void Plane::copySample(std::size_t target, const Plane& source, std::size_t index) {
    if (half) halves[target] = source.halves[index]; else floats[target] = source.floats[index];
}
Preview::Preview() {
    const auto start = Clock::now();
    static_assert(sizeof(float) == 4 && sizeof(IMATH_NAMESPACE::half) == 2);
    static std::once_flag threads;
    std::call_once(threads, [] { exr::setGlobalThreadCount(std::clamp<unsigned>(std::thread::hardware_concurrency(),4u,16u)); });
    exr::Header::setMaxImageSize(16384,16384);
    exr::Header::setMaxTileSize(16384,16384);
    initializationMs_ = elapsed(start);
}
struct Preview::Input {
    exr::MultiPartInputFile file;
    Input(const std::string& name, int threads) : file(name.c_str(), threads) {}
};
std::shared_ptr<const Header> Preview::header(const std::string& filename, bool& hit, std::shared_ptr<Input>& input) {
    // Share immutable metadata across workers, never file handles or pixel planes.
    // No directory or file I/O is performed with this lock held.
    static std::mutex cacheMutex;
    static std::list<std::shared_ptr<const Header>> headers;
    const auto key = fileKey(filename);
    const auto findHeader = [&]() -> std::shared_ptr<const Header> {
        for (auto it = headers.begin(); it != headers.end(); ++it) {
            if ((*it)->key != key) continue;
            headers.splice(headers.end(), headers, it);
            return headers.back();
        }
        return {};
    };
    {
        std::lock_guard lock(cacheMutex);
        if (auto found = findHeader()) { hit = true; return found; }
    }
    hit = false;
    input = std::make_shared<Input>(filename, normalThreads());
    auto& file = input->file;
    if (file.parts() < 1 || file.parts() > 32) throw std::runtime_error("EXR Part 数量超过上限。");
    Header result; result.key = key;
    for (int index = 0; index < file.parts(); ++index) {
        const auto& h = file.header(index);
        if (h.hasType() && exr::isDeepData(h.type())) throw std::runtime_error("当前版本不支持 Deep EXR。");
        const auto dw = h.dataWindow();
        const std::int64_t width = static_cast<std::int64_t>(dw.max.x) - dw.min.x + 1;
        const std::int64_t height = static_cast<std::int64_t>(dw.max.y) - dw.min.y + 1;
        if (width < 1 || height < 1 || width > 16384 || height > 16384 || width*height > 32*MiB)
            throw std::runtime_error("EXR 尺寸超过读取上限。");
        Part part; part.width = static_cast<int>(width); part.height = static_cast<int>(height);
        for (auto channel = h.channels().begin(); channel != h.channels().end(); ++channel) {
            if (channel.channel().xSampling != 1 || channel.channel().ySampling != 1)
                throw std::runtime_error("当前版本不支持子采样通道。");
            part.channels.emplace_back(channel.name());
            part.types.push_back(static_cast<int>(channel.channel().type));
            if (part.channels.size() > 256) throw std::runtime_error("EXR 通道数超过上限。");
        }
        if (part.channels.empty()) throw std::runtime_error("EXR 没有可读取通道。");
        part.chunkBytes = chunkBytes(h, part);
        part.metadata = {{"name", h.hasName() ? h.name() : ""}, {"width",width}, {"height",height},
            {"channels",part.channels}, {"dataWindow",window(dw)}, {"displayWindow",window(h.displayWindow())},
            {"compression",static_cast<int>(h.compression())}};
        result.parts.push_back(std::move(part));
    }
    if (fileKey(filename) != key) throw std::runtime_error("读取时文件发生变化，请重新打开。");
    // Metadata shares the same bounded protocol as the previous helper.
    if (result.metadata().dump().size() > MiB/2) throw std::runtime_error("EXR 头信息超过上限。");
    auto published = std::make_shared<const Header>(std::move(result));
    std::lock_guard lock(cacheMutex);
    if (auto found = findHeader()) return found;
    headers.push_back(published);
    if (headers.size() > 256) headers.pop_front();
    return published;
}
std::shared_ptr<Plane> Preview::read(const std::string& filename, const Header& info, int partIndex,
    const std::vector<std::string>& names, bool& hit, Json* timing,
    std::shared_ptr<Input> input, std::size_t& scratchBytes) {
    const auto start = Clock::now();
    for (auto it = planes_.end(); it != planes_.begin();) {
        --it;
        const auto& plane = *it;
        if (plane->fileKey != info.key || plane->partIndex != partIndex) continue;
        if (!std::all_of(names.begin(), names.end(), [&](const auto& name) {
                return std::find(plane->channels.begin(), plane->channels.end(), name) != plane->channels.end();
            })) continue;
        auto result = plane; planes_.splice(planes_.end(), planes_, it);
        scratchBytes = result->decodeScratchBytes;
        hit = true; if (timing) (*timing)["sourceReadDecodeMs"] = elapsed(start);
        return result;
    }
    hit = false;
    const auto& part = info.parts.at(partIndex);
    auto plane = std::make_shared<Plane>();
    plane->fileKey = info.key; plane->partIndex = partIndex;
    plane->width = part.width; plane->height = part.height;
    const std::size_t pixels = static_cast<std::size_t>(part.width) * part.height;
    // Keep the small-Part cache path. For large Parts, gather exact indices in
    // file order, so intervening AOVs are skipped and repeated scalars occur once.
    const bool wholePart = pixels * part.channels.size() * sizeof(float) <= PlaneLimit;
    std::vector<std::size_t> indices;
    indices.reserve(wholePart ? part.channels.size() : names.size());
    plane->half = true;
    for (std::size_t i = 0; i < part.channels.size(); ++i) {
        if (!wholePart && std::find(names.begin(),names.end(),part.channels[i]) == names.end()) continue;
        indices.push_back(i);
        plane->channels.push_back(part.channels[i]);
        if (part.types[i] != exr::HALF) plane->half = false;
    }
    const std::size_t samples = pixels * indices.size();
    const std::size_t destinationBytes = samples * (plane->half ? 2 : 4);
    if (!samples || destinationBytes > PreviewLimit)
        throw std::runtime_error("所选 EXR 通道的像素缓冲区无效或超过 512 MiB。");
    const int threads = decodeThreads(part, destinationBytes);
    scratchBytes = workerScratch(part) * threads;
    plane->decodeScratchBytes = scratchBytes;
    const auto openStart = Clock::now();
    Clock::time_point closeStart;
    {
        // Reuse this request's header stream unless the chunk budget requires fewer workers.
        const bool reuse = input && threads == normalThreads();
        if (!reuse) {
            input.reset();
            input = std::make_shared<Input>(filename, threads);
        }
        auto& source = input->file;
        if (timing) {
            (*timing)["reusedHeaderStream"] = reuse;
            (*timing)["decodeThreads"] = threads;
            (*timing)["scratchEstimateBytes"] = scratchBytes;
        }
        if (timing) (*timing)["sourceOpenMs"] = elapsed(openStart);
        const auto selectStart = Clock::now();
        if (source.parts() != static_cast<int>(info.parts.size())) throw std::runtime_error("EXR Part 在读取时发生变化。");
        const auto& h = source.header(partIndex);
        if (window(h.dataWindow()) != part.metadata.at("dataWindow") ||
            (h.hasName() ? h.name() : "") != part.metadata.at("name").get<std::string>())
            throw std::runtime_error("EXR 头信息在读取时发生变化。");
        for (std::size_t i=0; i<plane->channels.size(); ++i) {
            const auto* channel = h.channels().findChannel(plane->channels[i].c_str());
            if (!channel || channel->xSampling != 1 || channel->ySampling != 1 || channel->type != part.types[indices[i]])
                throw std::runtime_error("EXR 通道在读取时发生变化。");
        }
        if (timing) (*timing)["partValidationMs"] = elapsed(selectStart);
        plane->allocate(samples, timing);
        if (timing) (*timing)["outputAllocationBytes"] = plane->byteSize();
        const auto frameBufferStart = Clock::now();
        const std::size_t sampleBytes = plane->half ? 2 : 4;
        const std::size_t stride = plane->channels.size()*sampleBytes;
        exr::FrameBuffer frame;
        for (std::size_t i=0; i<plane->channels.size(); ++i) {
            auto* base = static_cast<char*>(plane->data()) + i*sampleBytes;
            frame.insert(plane->channels[i], exr::Slice::Make(plane->half ? exr::HALF : exr::FLOAT,
                base, h.dataWindow(), stride, stride*part.width));
        }
        if (timing) (*timing)["frameBufferSetupMs"] = elapsed(frameBufferStart);
        if (timing) (*timing)["partSelectMs"] = elapsed(selectStart);
        const auto pixelsStart = Clock::now();
        if (h.hasTileDescription()) {
            exr::TiledInputPart input(source,partIndex);
            input.setFrameBuffer(frame);
            if (timing) (*timing)["partAttachMs"] = elapsed(pixelsStart);
            const auto readStart=Clock::now();
            input.readTiles(0,input.numXTiles(0)-1,0,input.numYTiles(0)-1,0,0);
            if (timing) (*timing)["pixelReadCallMs"] = elapsed(readStart);
        } else {
            exr::InputPart input(source,partIndex);
            input.setFrameBuffer(frame);
            if (timing) (*timing)["partAttachMs"] = elapsed(pixelsStart);
            const auto readStart=Clock::now();
            input.readPixels(h.dataWindow().min.y,h.dataWindow().max.y);
            if (timing) (*timing)["pixelReadCallMs"] = elapsed(readStart);
        }
        if (timing) (*timing)["pixelReadDecodeMs"] = elapsed(pixelsStart);
        closeStart = Clock::now();
    }
    input.reset();
    if (timing) (*timing)["sourceCloseMs"] = elapsed(closeStart);
    if (fileKey(filename) != info.key) throw std::runtime_error("读取时文件发生变化，请重新打开。");
    if (plane->byteSize() <= PlaneLimit) {
        while (!planes_.empty() && planeBytes_+plane->byteSize() > PlaneLimit) {
            planeBytes_ -= planes_.front()->byteSize(); planes_.pop_front();
        }
        planeBytes_ += plane->byteSize(); planes_.push_back(plane);
    }
    if (timing) (*timing)["sourceReadDecodeMs"] = elapsed(start);
    return plane;
}
} // namespace owl
