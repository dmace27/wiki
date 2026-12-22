#include "kc/extraction/blank_page.hpp"

#include "../page_image_fixture.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>

using kc::extraction::is_blank_page;
using kc::test::PageImage;

namespace {

bool is_blank(const PageImage& page) {
  kc::test::TemporaryDirectory temporary;
  const auto path = temporary.path() / "page.png";
  page.save(path);
  return is_blank_page(path);
}

/// Dots every 100 by 90 pixels, like a decorated notebook cover.
PageImage dotted_cover() {
  PageImage page(10U);
  for (std::size_t y = 20; y < PageImage::height; y += 90U) {
    for (std::size_t x = 15; x < PageImage::width; x += 100U) page.fill(x, y, 12U, 12U, 255U);
  }
  return page;
}

PageImage ruled_paper() {
  PageImage page;
  for (std::size_t y = 30; y < PageImage::height; y += 42U) page.fill(0, y, PageImage::width, 1U, 170U);
  return page.fill(40U, 0, 1U, PageImage::height, 200U);  // Margin line.
}

/// A pen stroke shaped like a small "7".
PageImage with_writing(PageImage page) {
  return page.fill(120U, 150U, 10U, 2U, 90U).fill(128U, 150U, 2U, 14U, 90U);
}

}  // namespace

TEST_CASE("solid, patterned, and ruled pages without writing are blank", "[blank-page]") {
  CHECK(is_blank(PageImage()));
  CHECK(is_blank(PageImage(10U)));
  CHECK(is_blank(PageImage().fill(50U, 50U, 40U, 40U, 250U)));  // Too faint to see.
  CHECK(is_blank(dotted_cover()));
  CHECK(is_blank(ruled_paper()));
}

TEST_CASE("one small mark makes any page not blank", "[blank-page]") {
  CHECK_FALSE(is_blank(with_writing(PageImage())));
  CHECK_FALSE(is_blank(with_writing(dotted_cover())));
  CHECK_FALSE(is_blank(with_writing(ruled_paper())));
  CHECK_FALSE(is_blank(PageImage().fill(150U, 200U, 3U, 3U)));
}

TEST_CASE("an unreadable image is never called blank", "[blank-page]") {
  kc::test::TemporaryDirectory temporary;
  CHECK_FALSE(is_blank_page(temporary.path() / "missing.png"));
  const auto path = temporary.path() / "broken.png";
  std::ofstream(path) << "not a PNG";
  CHECK_FALSE(is_blank_page(path));
}
