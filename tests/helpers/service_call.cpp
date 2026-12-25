// Answer one request on stdin through the shared library the Mac app loads.
// Scripts use it to test the real C functions, also in sanitizer builds,
// whose libraries can't be loaded into an ordinary Python process.
#include "kc/service/kc_service.h"

#include <iostream>
#include <iterator>
#include <string>

int main() {
  const std::string request{std::istreambuf_iterator<char>(std::cin), {}};
  char* response = kc_service_call(request.c_str());
  std::cout << response << '\n';
  kc_service_free(response);
  return 0;
}
