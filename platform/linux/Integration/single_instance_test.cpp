#include "system_services.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <poll.h>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <future>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using rivet::system::SingleInstanceLease;
using namespace std::chrono_literals;
void require(bool ok, char const* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Peer {
  int fd = -1;
  explicit Peer(std::string const& id) {
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char byte : id) {
      hash ^= byte;
      hash *= 1099511628211ull;
    }
    auto name = std::string("\0rivet-single-instance-", 23) +
                id.substr(0, 40) + "-" + std::to_string(hash);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, name.data(), name.size());
    fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    require(fd >= 0, "peer socket");
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address),
                  sizeof(address) - sizeof(address.sun_path) + name.size()) != 0) {
      ::close(fd);
      throw std::runtime_error("peer connect");
    }
  }
  ~Peer() { ::close(fd); }
  Peer(Peer const&) = delete;
  Peer& operator=(Peer const&) = delete;
  void word(std::uint32_t value) {
    require(::send(fd, &value, sizeof(value), MSG_NOSIGNAL) == sizeof(value),
            "peer frame write");
  }
  void expect_closed() {
    pollfd watched{fd, POLLIN, 0};
    require(::poll(&watched, 1, 3500) > 0, "peer read deadline");
    char byte = 0;
    auto n = ::recv(fd, &byte, 1, MSG_DONTWAIT);
    require(n == 0 || (n < 0 && errno == ECONNRESET),
            "invalid frame acknowledged or peer remained open");
  }
};

std::size_t descriptor_count() {
  // The iterator's own directory descriptor is included consistently in
  // every snapshot. No other worker remains alive at these checkpoints.
  return static_cast<std::size_t>(std::distance(
      std::filesystem::directory_iterator("/proc/self/fd"),
      std::filesystem::directory_iterator{}));
}
}

int main() {
  auto id = "rivet-ipc-regression-" + std::to_string(::getpid());
  const auto baseline = descriptor_count();
  for (int iteration = 0; iteration < 32; ++iteration) {
    {
      SingleInstanceLease lease(id);
      require(lease.is_primary(), "repeated lease acquisition");
      lease.set_activation_handler([](auto) {});
      SingleInstanceLease secondary(id);
      require(secondary.forward_arguments({"cycle"}), "repeated forwarding");
      { Peer peer(id); peer.word(1); peer.word(4097); peer.expect_closed(); }
    }
    require(descriptor_count() == baseline, "IPC descriptor leak across lifecycle");
  }
  // Declare callback-owned state before the watcher so unwinding a failed
  // assertion joins the watcher before destroying its captured state.
  std::promise<std::vector<std::string>> received;
  auto delivery = received.get_future();
  auto primary = std::make_unique<SingleInstanceLease>(id);
  SingleInstanceLease secondary(id);
  require(primary->is_primary() && !secondary.is_primary(), "lease ownership");
  primary->set_activation_handler([&](auto args) { received.set_value(std::move(args)); });
  require(!secondary.forward_arguments(std::vector<std::string>(65, "x")),
          "oversized count accepted");
  require(!secondary.forward_arguments({std::string(4097, 'x')}),
          "oversized argument accepted");
  { Peer peer(id); peer.word(65); peer.expect_closed(); }
  { Peer peer(id); peer.word(1); peer.word(4097); peer.expect_closed(); }
  { Peer peer(id); peer.word(1); peer.word(16); }
  {
    Peer peer(id);
    peer.word(1);
    // Keep the incomplete connection open until the receiver closes it.
    peer.expect_closed();
  }
  require(secondary.forward_arguments({"valid", std::string(4096, 'v')}),
          "normal forwarding after invalid peers");
  require(delivery.wait_for(2s) == std::future_status::ready, "missing delivery");
  require(delivery.get() == std::vector<std::string>({"valid", std::string(4096, 'v')}),
          "wrong delivery");
  {
    Peer peer(id);
    peer.word(1);
    std::this_thread::sleep_for(50ms);
    auto start = std::chrono::steady_clock::now();
    primary.reset();
    require(std::chrono::steady_clock::now() - start < 1500ms,
            "destruction waited for incomplete frame deadline");
    peer.expect_closed();
  }
  SingleInstanceLease replacement(id);
  require(replacement.is_primary(), "lease not released");
}
