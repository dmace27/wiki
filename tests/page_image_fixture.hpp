#pragma once

#include <png.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace kc::test {

/// A small grayscale page to draw on and save as a real PNG.
class PageImage {
 public:
  explicit PageImage(const std::uint8_t paper = 255U) : pixels_(width * height, paper) {}

  PageImage& fill(const std::size_t left, const std::size_t top, const std::size_t columns,
                  const std::size_t rows, const std::uint8_t color = 0U) {
    for (auto y = top; y < std::min(top + rows, height); ++y) {
      for (auto x = left; x < std::min(left + columns, width); ++x) pixels_[y * width + x] = color;
    }
    return *this;
  }

  void save(const std::filesystem::path& path) const {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = width;
    image.height = height;
    image.format = PNG_FORMAT_GRAY;
    if (png_image_write_to_file(&image, path.string().c_str(), 0, pixels_.data(), 0, nullptr) == 0) {
      throw std::runtime_error("could not write fixture PNG");
    }
  }

  static constexpr std::size_t width = 300;
  static constexpr std::size_t height = 400;

 private:
  std::vector<std::uint8_t> pixels_;
};

}  // namespace kc::test
