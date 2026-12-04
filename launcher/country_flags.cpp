#include "country_flags.h"

#include <cstring>
#include <memory>

#include "embedded_file.h"
#include "third_party/nanosvg/nanosvg.h"
#include "third_party/nanosvg/nanosvgrast.h"

namespace aln {

extern const EmbeddedFile kCountryFlagFiles[];

namespace {

const EmbeddedFile* FindFlag(const std::string& code) {
    if (code.size() != 2) return nullptr;
    const std::string name = code + ".svg";
    for (const EmbeddedFile* file = kCountryFlagFiles; file->name; ++file) {
        if (name == file->name) return file;
    }
    return nullptr;
}

} // namespace

bool HasCountryFlag(const std::string& code) { return FindFlag(code) != nullptr; }

FlagImage RenderCountryFlag(const std::string& code, int height) {
    const EmbeddedFile* file = FindFlag(code);
    if (!file || height < 4 || height > 256) return {};
    std::string text(reinterpret_cast<const char*>(file->data), file->size);
    const std::unique_ptr<NSVGimage, decltype(&nsvgDelete)> image(nsvgParse(text.data(), "px", 96.0f), nsvgDelete);
    const std::unique_ptr<NSVGrasterizer, decltype(&nsvgDeleteRasterizer)> rasterizer(nsvgCreateRasterizer(),
                                                                                      nsvgDeleteRasterizer);
    if (!image || !rasterizer || !(image->width > 0.0f) || !(image->height > 0.0f)) return {};
    FlagImage flag;
    flag.height = height;
    flag.width = (height * 4 + 2) / 3;
    flag.rgba.assign(size_t(flag.width) * size_t(flag.height) * 4, 0);
    const float scale = float(flag.height) / image->height;
    nsvgRasterize(rasterizer.get(), image.get(), 0.0f, 0.0f, scale, flag.rgba.data(), flag.width, flag.height, flag.width * 4);
    return flag;
}

} // namespace aln
