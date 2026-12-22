#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace kc::source_import {

/// Return the producer or creator a PDF names when it is a handwriting app,
/// such as Goodnotes or Notability, or iOS's "Quartz PDFContext", which those
/// apps use to write their exports.
///
/// This is only a hint that a source may be handwritten: an iPad app can also
/// export typed text, and the metadata is not always readable (for example
/// when it is stored in a compressed object stream). It reads the plain
/// document information dictionary (`/Producer`, `/Creator`) and XMP metadata
/// (`pdf:Producer`, `xmp:CreatorTool`). The file is read in chunks, so large
/// PDFs are never loaded into memory. Returns nothing when no name matches or
/// the file cannot be read.
[[nodiscard]] std::optional<std::string> handwriting_app_producer(
    const std::filesystem::path& pdf_path);

/// The same check on bytes already in memory; used by tests.
[[nodiscard]] std::optional<std::string> handwriting_app_producer_in(std::string_view pdf_bytes);

}  // namespace kc::source_import
