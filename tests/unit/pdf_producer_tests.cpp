#include "kc/import/pdf_producer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using kc::source_import::handwriting_app_producer_in;

TEST_CASE("handwriting apps are recognized from PDF metadata", "[pdf-producer]") {
  SECTION("Goodnotes export through iOS, with escaped parentheses") {
    const std::string pdf =
        "%PDF-1.3\n1 0 obj\n<< /Producer (iOS Version 26.6.2 \\(Build 23G90\\) Quartz "
        "PDFContext) /CreationDate (D:20261126) >>\nendobj\n";
    CHECK(handwriting_app_producer_in(pdf) == "iOS Version 26.6.2 (Build 23G90) Quartz PDFContext");
  }
  SECTION("app named as creator") {
    CHECK(handwriting_app_producer_in("<< /Creator (GoodNotes 5) /Producer (PDFKit) >>") ==
          "GoodNotes 5");
  }
  SECTION("UTF-16 hexadecimal string") {
    // "Notability" with a byte order mark.
    const std::string pdf =
        "<< /Producer <FEFF004E006F0074006100620069006C006900740079> >>";
    CHECK(handwriting_app_producer_in(pdf) == "Notability");
  }
  SECTION("XMP element and attribute") {
    CHECK(handwriting_app_producer_in("<pdf:Producer>Noteshelf 3</pdf:Producer>") == "Noteshelf 3");
    CHECK(handwriting_app_producer_in("<rdf:Description xmp:CreatorTool=\"reMarkable\"/>") ==
          "reMarkable");
  }
}

TEST_CASE("typed PDFs are not mistaken for handwriting", "[pdf-producer]") {
  // macOS uses the same PDF writer for every printed document.
  CHECK_FALSE(handwriting_app_producer_in(
      "<< /Producer (macOS Version 15.1 \\(Build 24B83\\) Quartz PDFContext) >>"));
  CHECK_FALSE(handwriting_app_producer_in("<< /Producer (pdfTeX-1.40.26) /Creator (LaTeX) >>"));
  // An indirect value, an unterminated string, and no metadata at all.
  CHECK_FALSE(handwriting_app_producer_in("<< /Producer 12 0 R >>"));
  CHECK_FALSE(handwriting_app_producer_in("<< /Producer (Goodnotes"));
  CHECK_FALSE(handwriting_app_producer_in("%PDF-1.7 no info dictionary"));
}
