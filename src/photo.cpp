// Optional in-memory JPEG and still WebP input. No external processes or temporary PNGs.
#include "internal.hpp"
#include <fstream>
#include <memory>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}
namespace sbps::detail {
namespace {
template <auto release, class T> auto own(T *ptr) {
    auto free = [](T *p) { release(&p); };
    require(ptr, "FFmpeg allocation failed");
    return std::unique_ptr<T, decltype(free)>(ptr, free);
}
} // namespace
Image loadPhoto(const std::filesystem::path &path, bool jpeg) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    std::streamoff len = file.tellg();
    require(len > 0 && len <= 1 << 28, "Invalid or oversized JPEG/WebP input");
    auto codec = avcodec_find_decoder(jpeg ? AV_CODEC_ID_MJPEG : AV_CODEC_ID_WEBP);
    require(codec, "FFmpeg image decoder unavailable");
    auto ctx = own<avcodec_free_context>(avcodec_alloc_context3(codec));
    ctx->max_pixels = 1 << 28;
    ctx->err_recognition = AV_EF_EXPLODE;
    require(avcodec_open2(ctx.get(), codec, nullptr) >= 0, "Cannot initialize image decoder");
    auto packet = own<av_packet_free>(av_packet_alloc());
    auto frame = own<av_frame_free>(av_frame_alloc());
    require(av_new_packet(packet.get(), static_cast<int>(len)) >= 0, "Image allocation failed");
    file.seekg(0);
    require(bool(file.read(reinterpret_cast<char *>(packet->data), len)), "Image read failed");
    require(avcodec_send_packet(ctx.get(), packet.get()) >= 0 &&
                avcodec_receive_frame(ctx.get(), frame.get()) >= 0,
            "JPEG/WebP decode failed");
    auto fmt = static_cast<AVPixelFormat>(frame->format);
    auto desc = av_pix_fmt_desc_get(fmt);
    require(desc, "Unknown pixel format");
    bool alpha = desc->flags & AV_PIX_FMT_FLAG_ALPHA;
    Image out{frame->width, frame->height, alpha ? 4 : 3, 8, {}};
    out.data.resize(out.byteCount());
    std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scale(
        sws_getContext(out.width, out.height, fmt, out.width, out.height,
                       alpha ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24, SWS_BILINEAR, nullptr, nullptr,
                       nullptr),
        sws_freeContext);
    uint8_t *dst[] = {out.data.data(), nullptr, nullptr, nullptr};
    int lines[] = {out.width * out.stride(), 0, 0, 0};
    require(scale && sws_scale(scale.get(), frame->data, frame->linesize, 0, out.height, dst,
                               lines) == out.height,
            "Image conversion failed");
    return out;
}
} // namespace sbps::detail
