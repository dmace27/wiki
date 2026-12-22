#include "kc/extraction/blank_page.hpp"

#include <png.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

namespace kc::extraction {
namespace {

/// Color difference, per 0-255 channel, too small to be a visible mark.
constexpr int color_tolerance = 16;

/// Shortest pattern shift to try, half an inch at the 150 DPI rendering
/// resolution. A shorter shift could match a pen stroke with itself. Finer
/// patterns still match, at a multiple of their spacing.
constexpr int minimum_shift = 75;

struct Image {
  int width{0};
  int height{0};
  std::vector<std::uint8_t> rgb;

  [[nodiscard]] bool contains(const int x, const int y) const {
    return x >= 0 && y >= 0 && x < width && y < height;
  }
  [[nodiscard]] int channel(const int x, const int y, const int index) const {
    const auto pixel = static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                       static_cast<std::size_t>(x);
    return rgb[pixel * 3U + static_cast<std::size_t>(index)];
  }
};

std::optional<Image> read_png(const std::filesystem::path& path) {
  png_image header{};
  header.version = PNG_IMAGE_VERSION;
  if (png_image_begin_read_from_file(&header, path.string().c_str()) == 0) return std::nullopt;
  header.format = PNG_FORMAT_RGB;
  // Transparent pixels keep the buffer's color, so start from white paper.
  Image image{.width = static_cast<int>(header.width),
              .height = static_cast<int>(header.height),
              .rgb = std::vector<std::uint8_t>(PNG_IMAGE_SIZE(header), 255U)};
  const bool complete =
      png_image_finish_read(&header, nullptr, image.rgb.data(), 0, nullptr) != 0;
  png_image_free(&header);
  if (!complete) return std::nullopt;
  return image;
}

bool is_one_color(const Image& image) {
  for (std::size_t channel = 0; channel < 3U; ++channel) {
    int lowest = 255;
    int highest = 0;
    for (auto at = channel; at < image.rgb.size(); at += 3U) {
      lowest = std::min<int>(lowest, image.rgb[at]);
      highest = std::max<int>(highest, image.rgb[at]);
    }
    if (highest - lowest > color_tolerance) return false;
  }
  return true;
}

/// Whether the pixel at (x, y) also appears at (other_x, other_y). It may lie
/// anywhere in the color range around that place, because a pattern whose
/// spacing is not a whole number of pixels has differently smoothed edges.
bool appears_at(const Image& image, const int x, const int y, const int other_x,
                const int other_y) {
  if (!image.contains(other_x, other_y)) return false;
  for (int index = 0; index < 3; ++index) {
    const int color = image.channel(x, y, index);
    if (std::abs(color - image.channel(other_x, other_y, index)) <= color_tolerance) continue;
    int lowest = 255;
    int highest = 0;
    for (int near_y = other_y - 1; near_y <= other_y + 1; ++near_y) {
      for (int near_x = other_x - 1; near_x <= other_x + 1; ++near_x) {
        if (!image.contains(near_x, near_y)) continue;
        lowest = std::min(lowest, image.channel(near_x, near_y, index));
        highest = std::max(highest, image.channel(near_x, near_y, index));
      }
    }
    if (color < lowest - color_tolerance || color > highest + color_tolerance) return false;
  }
  return true;
}

/// Whether one shift down or across maps every pixel onto a matching one.
/// Handwriting never repeats this exactly, so a page with any on it fails.
bool is_repeating_pattern(const Image& image) {
  int failed_x = 0;
  int failed_y = 0;
  const auto repeats = [&](const int x, const int y, const int shift_x, const int shift_y) {
    return appears_at(image, x, y, x + shift_x, y + shift_y) ||
           appears_at(image, x, y, x - shift_x, y - shift_y);
  };
  const auto matches_everywhere = [&](const int shift_x, const int shift_y) {
    // The mark that ruled out one shift usually rules out the next, so testing
    // it first avoids scanning the page again for almost every shift.
    if (!repeats(failed_x, failed_y, shift_x, shift_y)) return false;
    for (int y = 0; y < image.height; ++y) {
      for (int x = 0; x < image.width; ++x) {
        if (!repeats(x, y, shift_x, shift_y)) {
          failed_x = x;
          failed_y = y;
          return false;
        }
      }
    }
    return true;
  };
  // Up to half the page, every pixel has a counterpart on at least one side.
  for (int shift = minimum_shift; shift <= image.height / 2; ++shift) {
    if (matches_everywhere(0, shift)) return true;
  }
  for (int shift = minimum_shift; shift <= image.width / 2; ++shift) {
    if (matches_everywhere(shift, 0)) return true;
  }
  return false;
}

}  // namespace

bool is_blank_page(const std::filesystem::path& png_path) {
  const auto image = read_png(png_path);
  return image && (is_one_color(*image) || is_repeating_pattern(*image));
}

}  // namespace kc::extraction
