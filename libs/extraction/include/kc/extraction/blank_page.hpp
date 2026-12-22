#pragma once

#include <filesystem>

namespace kc::extraction {

/// Whether a rendered page shows only its background: one color, or a pattern
/// that repeats down or across the whole page, such as a decorated notebook
/// cover, ruled lines, or a grid.
///
/// Any mark that breaks the pattern makes this false, and so does an image that
/// cannot be read. A page is therefore never called blank by mistake because
/// OCR missed its writing.
[[nodiscard]] bool is_blank_page(const std::filesystem::path& png_path);

}  // namespace kc::extraction
