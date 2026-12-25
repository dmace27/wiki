#include "kc/service/kc_service.h"

#include "kc/service/service.hpp"

#include <cstdlib>
#include <cstring>
#include <string_view>

namespace {

/// Returned when there is no memory left to build a real answer. It is static,
/// so kc_service_free must recognize it.
char out_of_memory[] =
    R"({"ok":false,"error":{"code":"internal","message":"The Mac is out of memory. Close some apps, then try again."}})";

char* duplicate(const std::string_view text) noexcept {
  auto* copy = static_cast<char*>(std::malloc(text.size() + 1U));
  if (copy == nullptr) return out_of_memory;
  std::memcpy(copy, text.data(), text.size());
  copy[text.size()] = '\0';
  return copy;
}

}  // namespace

extern "C" char* kc_service_call(const char* request_json) {
  try {
    static const kc::service::Service service;
    const auto response = service.call(request_json == nullptr ? "" : request_json);
    return response.empty() ? out_of_memory : duplicate(response);
  } catch (...) {
    return out_of_memory;
  }
}

extern "C" void kc_service_free(char* response) {
  if (response != out_of_memory) std::free(response);
}
