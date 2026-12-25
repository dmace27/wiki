// kc-worker <method>: run one long job for the Mac app. The request comes on
// stdin and events go to stdout, one JSON object per line. The contract is in
// apps/mac/ENGINE.md.
//
// Stopping needs no code in the jobs. Everything reported as an item is
// already saved, and unfinished work is found and undone the next time the
// project opens, so SIGTERM may simply end the process at any point.

#include "kc/service/service.hpp"

#include <nlohmann/json.hpp>

#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

#if defined(__APPLE__)
#include <sys/event.h>
#elif defined(__linux__)
#include <sys/prctl.h>
#endif

namespace {

/// Stop this process and the programs it started, such as pdftoppm.
void stop_group() {
  // Never signal a group this process does not lead: it would be the caller's.
  if (getpgrp() == getpid()) kill(0, SIGTERM);
  raise(SIGTERM);
}

/// Stop when the app is gone, however it ended. Otherwise a model job could
/// keep the Mac busy for hours with nobody waiting for it.
void stop_with_parent(const pid_t parent) {
#if defined(__APPLE__)
  std::thread([parent] {
    const auto queue = kqueue();
    if (queue < 0) return;
    struct kevent change{};
    EV_SET(&change, static_cast<uintptr_t>(parent), EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    struct kevent event{};
    int received = -1;
    // Sleeps in the kernel until the parent exits.
    while ((received = kevent(queue, &change, 1, &event, 1, nullptr)) < 0 && errno == EINTR) {
    }
    const bool exited = received == 1 && (event.flags & EV_ERROR) == 0;
    const bool already_gone = (received == 1 && event.data == ESRCH) || (received < 0 && errno == ESRCH);
    if (exited || already_gone) stop_group();
  }).detach();
#elif defined(__linux__)
  prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
  if (getppid() != parent) stop_group();  // It ended before the watch began.
}

/// Write one event and flush it, so the app sees it at once.
void write_line(const nlohmann::json& event) {
  const auto line = event.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
  std::string_view rest = line;
  while (!rest.empty()) {
    const auto count = write(STDOUT_FILENO, rest.data(), rest.size());
    if (count > 0) {
      rest.remove_prefix(static_cast<std::size_t>(count));
    } else if (errno != EINTR) {
      stop_group();  // Nobody reads anymore.
      return;
    }
  }
}

}  // namespace

int main(const int argc, const char* const* argv) {
  const auto parent = getppid();
  // Lead a group of its own, so the app can stop this process and its children
  // together. This fails harmlessly for a process that already leads one.
  static_cast<void>(setpgid(0, 0));
  std::signal(SIGTERM, SIG_DFL);
  if (argc != 2) {
    std::cerr << "usage: kc-worker METHOD < request.json\n";
    return 2;
  }
  // A process started by launchd has no parent worth watching.
  if (parent > 1) stop_with_parent(parent);
  const std::string request{std::istreambuf_iterator<char>(std::cin), {}};
  return kc::service::Service().run(argv[1], request, write_line) ? 0 : 1;
}
