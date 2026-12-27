#include "internal.hpp"
#include <cstdio>
#include <memory>
#include <png.h>

namespace sbps {
namespace {
using detail::require;
using File = std::unique_ptr<FILE, int (*)(FILE *)>;

// Keep all owning objects in the caller so libpng's longjmp never skips
// a C++ destructor. Row pointers and the pixel buffer also live there.
struct Png {
    bool reading;
    png_structp png;
    png_infop info;
    std::vector<png_bytep> rows;
    explicit Png(bool read)
        : reading(read),
          png(read ? png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr)
                   : png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr)),
          info(png ? png_create_info_struct(png) : nullptr) {}
    Png(const Png &) = delete;
    Png &operator=(const Png &) = delete;
    ~Png() {
        if (reading)
            png_destroy_read_struct(&png, &info, nullptr);
        else
            png_destroy_write_struct(&png, &info);
    }
    void read(FILE *file, Image &image) {
        if (setjmp(png_jmpbuf(png)))
            throw std::runtime_error("PNG read failed");
        png_init_io(png, file);
        png_set_user_limits(png, 65535, 65535);
        png_read_info(png, info);
        image.width = static_cast<int>(png_get_image_width(png, info));
        image.height = static_cast<int>(png_get_image_height(png, info));
        int color = png_get_color_type(png, info);
        if (color == PNG_COLOR_TYPE_PALETTE)
            png_set_palette_to_rgb(png);
        if (color == PNG_COLOR_TYPE_GRAY && png_get_bit_depth(png, info) < 8)
            png_set_expand_gray_1_2_4_to_8(png);
        if (png_get_valid(png, info, PNG_INFO_tRNS))
            png_set_tRNS_to_alpha(png);
        png_set_interlace_handling(png);
        png_read_update_info(png, info);
        image.channels = png_get_channels(png, info);
        image.depth = png_get_bit_depth(png, info);
        size_t size = image.byteCount(), row = size / image.height;
        require(png_get_rowbytes(png, info) == row, "Unexpected PNG row layout");
        image.data.resize(size);
        rows.resize(image.height);
        for (int y = 0; y < image.height; ++y)
            rows[y] = image.data.data() + row * y;
        png_read_image(png, rows.data());
        png_read_end(png, nullptr);
    }
    void write(FILE *file, const Image &image) {
        if (setjmp(png_jmpbuf(png)))
            throw std::runtime_error("PNG write failed");
        png_init_io(png, file);
        constexpr int colors[] = {PNG_COLOR_TYPE_GRAY, PNG_COLOR_TYPE_GRAY_ALPHA,
                                  PNG_COLOR_TYPE_RGB, PNG_COLOR_TYPE_RGBA};
        png_set_IHDR(png, info, image.width, image.height, image.depth, colors[image.channels - 1],
                     PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
        png_write_info(png, info);
        for (int y = 0; y < image.height; ++y)
            png_write_row(png, image.data.data() + size_t(y) * image.width * image.stride());
        png_write_end(png, nullptr);
    }
};
} // namespace
Image loadImage(const std::filesystem::path &path) {
    File file(std::fopen(path.string().c_str(), "rb"), std::fclose);
    require(bool(file), "Cannot open input image");
    uint8_t signature[12]{};
    auto count = std::fread(signature, 1, sizeof(signature), file.get());
#ifdef SBPS_FFMPEG
    bool jpeg = signature[0] == 255 && signature[1] == 216;
    if (jpeg || (count == 12 && std::equal(signature, signature + 4, "RIFF") &&
                 std::equal(signature + 8, signature + 12, "WEBP")))
        return detail::loadPhoto(path, jpeg);
#endif
    require(count >= 8 && !png_sig_cmp(signature, 0, 8), "Unsupported image format");
    require(std::fseek(file.get(), 0, SEEK_SET) == 0, "Cannot seek input image");
    Image image;
    Png png(true);
    require(png.info, "Cannot initialize libpng");
    png.read(file.get(), image);
    return image;
}
void savePNG(const std::filesystem::path &path, const Image &image) {
    image.validate();
    File file(std::fopen(path.string().c_str(), "wb"), std::fclose);
    require(bool(file), "Cannot create PNG");
    Png png(false);
    require(png.info, "Cannot initialize libpng");
    png.write(file.get(), image);
    require(std::fclose(file.release()) == 0, "PNG close failed");
}
} // namespace sbps
