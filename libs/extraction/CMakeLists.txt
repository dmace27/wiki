# The extraction library owns native text extraction, PDF page rendering,
# local OCR adapters, and page-level persistence.
add_library(kc_extraction STATIC
  src/adapters.cpp
  src/blank_page.cpp
  src/extractor.cpp
)

add_library(kc::extraction ALIAS kc_extraction)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  target_sources(kc_extraction PRIVATE src/apple_vision_ocr.mm)
  set_target_properties(kc_extraction PROPERTIES OBJCXX_STANDARD 23
                                              OBJCXX_STANDARD_REQUIRED YES)
  set_source_files_properties(src/apple_vision_ocr.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  find_library(KC_VISION_FRAMEWORK Vision REQUIRED)
  find_library(KC_FOUNDATION_FRAMEWORK Foundation REQUIRED)
  target_link_libraries(kc_extraction PRIVATE ${KC_VISION_FRAMEWORK} ${KC_FOUNDATION_FRAMEWORK})
  target_compile_definitions(kc_extraction PRIVATE KC_HAS_APPLE_VISION)
endif()

target_include_directories(
  kc_extraction
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(
  kc_extraction
  PUBLIC kc::domain
  PRIVATE
    kc::import
    kc::storage
    nlohmann_json::nlohmann_json
    PNG::PNG
    unofficial::sqlite3::sqlite3
    kc_project_options
)
