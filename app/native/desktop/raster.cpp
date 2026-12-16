// SPDX-License-Identifier: GPL-3.0-or-later
#include "core.hpp"
#include <QColorSpace>
#include <QFile>
#include <QImageIOHandler>
#include <QImageReader>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace owl::desktop {
namespace {
struct RasterStorage {
    const QImage image;
    explicit RasterStorage(QImage pixels):image(std::move(pixels)){
        rasterPixelBytes.fetch_add(size_t(image.sizeInBytes()),std::memory_order_relaxed);
    }
    ~RasterStorage(){rasterPixelBytes.fetch_sub(size_t(image.sizeInBytes()),std::memory_order_relaxed);}
};
QSize previewSize(QSize original,int divisor,int edge){
    if(!edge)return {(original.width()+divisor-1)/divisor,(original.height()+divisor-1)/divisor};
    const double scale=std::min(1.0/divisor,double(edge)/std::max(original.width(),original.height()));
    return {std::max(1,int(std::nearbyint(original.width()*scale))),
            std::max(1,int(std::nearbyint(original.height()*scale)))};
}
void validateSize(QSize size){
    if(size.isEmpty()||size.width()>16384||size.height()>16384||
       size_t(size.width())*size.height()>32*MiB)
        throw std::runtime_error("图像尺寸无效或超过读取上限。");
}
}
std::shared_ptr<Frame> decodeRaster(const Json& request,bool png,bool diagnostics){
    const auto started=Clock::now();
    const auto& filename=request.at("file").get_ref<const std::string&>();
    const auto path=std::filesystem::u8path(filename);
    const auto modified=std::filesystem::last_write_time(path);
    QFile file(QString::fromUtf8(filename.data(),qsizetype(filename.size())));
    if(!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("无法打开图像，请检查文件路径和读取权限。");
    const auto fileBytes=file.size();
    QImageReader reader(&file,png?QByteArrayLiteral("png"):QByteArrayLiteral("jpeg"));
    reader.setAutoDetectImageFormat(false);
    reader.setAutoTransform(true);
    const auto raw=reader.size();
    if(!raw.isValid())throw std::runtime_error(png?"无法读取 PNG 文件头。":"无法读取 JPEG 文件头。");
    validateSize(raw);
    const bool rotate=reader.transformation().testFlag(QImageIOHandler::TransformationRotate90);
    const QSize display=rotate?raw.transposed():raw;
    const double headerMs=elapsed(started);
    // Always expose A for PNG so opaque and transparent frames can coexist.
    Json names=Json::array({"R","G","B"});
    if(png)names.push_back("A");
    auto frame=std::make_shared<Frame>();
    const Json part={{"name",""},{"width",display.width()},{"height",display.height()},{"channels",names}};
    frame->metadata={{"sourceParts",Json::array({part})}};
    if(!request.contains("view")||request.at("view").is_null()){
        if(diagnostics)frame->metadata["diagnostics"]={{"decoder",png?"qt-png":"qt-jpeg"},{"timing",{{"headerMs",headerMs}}}};
        return frame;
    }
    const int divisor=request.value("divisor",1),edge=request.value("maxEdge",0);
    if((divisor!=1&&divisor!=2&&divisor!=3&&divisor!=4&&divisor!=8)||(edge!=0&&edge!=300))
        throw std::runtime_error("预览分辨率无效。");
    const auto target=previewSize(raw,divisor,edge);
    // JPEG can scale in the decoder. PNG is reduced after decoding, before
    // expanding high precision samples or applying the embedded profile.
    if(!png&&raw!=target)reader.setScaledSize(target);
    const auto readStart=Clock::now();
    QImage image=reader.read();
    if(image.isNull())throw std::runtime_error(png?"PNG 帧读取失败，请检查文件是否完整。":"JPEG 帧读取失败，请检查文件是否完整。");
    validateSize(image.size());
    if(std::filesystem::file_size(path)!=std::uintmax_t(fileBytes)||std::filesystem::last_write_time(path)!=modified)
        throw std::runtime_error("读取时图像发生变化，请重新打开。");
    const auto sourceBytes=size_t(image.sizeInBytes());
    const auto prepareStart=Clock::now();
    const double readMs=elapsed(readStart);
    const QSize wanted=rotate?target.transposed():target;
    const bool high=image.depth()>32||image.format()==QImage::Format_Grayscale16;
    if(image.size()!=wanted)image=image.scaled(wanted,Qt::IgnoreAspectRatio,Qt::FastTransformation);
    if(image.isNull())throw std::runtime_error("图像缩放失败，内存不足。");
    const auto format=high?QImage::Format_RGBA32FPx4:QImage::Format_RGBA8888;
    const QColorSpace srgb(QColorSpace::SRgb);
    if(image.colorSpace().isValid()&&image.colorSpace()!=srgb)
        image=image.convertedToColorSpace(srgb,format);
    else if(image.format()!=format)
        image=std::move(image).convertToFormat(format);
    if(image.isNull()||image.format()!=format||image.bytesPerLine()!=qsizetype(wanted.width())*(high?16:4))
        throw std::runtime_error("图像像素格式转换失败。");
    const auto storage=std::make_shared<RasterStorage>(std::move(image));
    frame->raster=std::shared_ptr<const void>(storage,storage->image.constBits());
    frame->width=wanted.width();frame->height=wanted.height();frame->channels=4;
    frame->unorm8=!high;
    frame->mapping={0,1,2,png?3:-1};
    frame->decodeWorkingBytes=sourceBytes+frame->bytes()+32*MiB;
    if(diagnostics){
        frame->metadata["diagnostics"]={{"decoder",png?"qt-png":"qt-jpeg"},
            {"fileBytes",fileBytes},{"sourceWidth",display.width()},{"sourceHeight",display.height()},
            {"outputBytes",frame->bytes()},{"outputPixelType",high?"float32":"unorm8"},
            {"liveUniquePixelBytes",livePixelBytes()},
            {"timing",{{"headerMs",headerMs},{"pixelReadCallMs",readMs},
                {"selectResizePackMs",elapsed(prepareStart)},{"workingEstimateBytes",frame->decodeWorkingBytes}}}};
    }
    return frame;
}
}
