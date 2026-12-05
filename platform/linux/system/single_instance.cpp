#include "system_services.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace rivet::system {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kActivationTimeout = std::chrono::seconds(2);

// Bound the entire frame, not each individual read. A peer sending one
// byte at a time must not hold the watcher or block shutdown indefinitely.
bool wait_ready(int fd, short events, int wake_fd, Clock::time_point deadline) {
  for (;;) {
    auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    if (remaining.count() <= 0) return false;
    pollfd watched[2]{{fd, events, 0}, {wake_fd, POLLIN, 0}};
    int ready = ::poll(watched, wake_fd >= 0 ? 2 : 1, static_cast<int>(remaining.count()));
    if (ready < 0 && errno == EINTR) continue;
    return ready > 0 && watched[1].revents == 0 &&
           (watched[0].revents & events) != 0;
  }
}

void send_all(int fd, void const* data, std::size_t size, Clock::time_point deadline) {
  auto bytes = static_cast<char const*>(data);
  while (size) {
    if (!wait_ready(fd, POLLOUT, -1, deadline)) throw std::runtime_error("activation write timeout");
    auto n = ::send(fd, bytes, size, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
    if (n <= 0) throw std::runtime_error("activation write failed");
    bytes += n;
    size -= static_cast<std::size_t>(n);
  }
}

std::uint64_t fnv1a(std::string const& value) {
  std::uint64_t hash = 1469598103934665603ull;
  for (unsigned char byte : value) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash;
}


void write_size(int fd, std::uint32_t value, Clock::time_point deadline) {
  send_all(fd, &value, sizeof(value), deadline);
}


std::vector<std::string> read_arguments(int fd, int wake_fd) {
  auto deadline = Clock::now() + kActivationTimeout;
  auto read_exact = [fd, wake_fd, deadline](void* data, std::size_t size) {
    char* bytes = static_cast<char*>(data);
    std::size_t remaining = size;
    while (remaining > 0) {
      if (!wait_ready(fd, POLLIN, wake_fd, deadline))
        throw std::runtime_error("activation read cancelled or timed out");
      ssize_t received = ::recv(fd, bytes, remaining, MSG_DONTWAIT);
      if (received == 0)
        throw std::runtime_error("activation stream closed before completion");
      if (received < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        throw std::runtime_error(std::string("single-instance read failed: ") +
                                 std::strerror(errno));
      }
      bytes += received;
      remaining -= static_cast<std::size_t>(received);
    }
  };
  std::uint32_t count = 0;
  read_exact(&count, sizeof(count));
  if (count > 64) throw std::runtime_error("activation argument count exceeds the limit");
  std::vector<std::string> arguments;
  arguments.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    std::uint32_t size = 0;
    read_exact(&size, sizeof(size));
    if (size > 4096) throw std::runtime_error("activation argument exceeds the size limit");
    std::string argument(size, '\0');
    if (size > 0) read_exact(argument.data(), size);
    arguments.push_back(std::move(argument));
  }
  return arguments;
}


std::string abstract_lease_name(std::string const& application_id) {
  // Abstract-namespace names are limited to about 107 bytes; long
  // application ids collapse to a bounded prefix plus a stable hash. The
  // leading NUL is what selects the abstract namespace, so the prefix is
  // constructed with an explicit length instead of a strlen'd literal.
  return std::string("\0rivet-single-instance-", 23) +
         application_id.substr(0, 40) + "-" +
         std::to_string(fnv1a(application_id));
}


}  // namespace

SingleInstanceLease::SingleInstanceLease(std::string const& application_id)
    : application_id_(application_id) {
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0)
    throw std::runtime_error(std::string("single-instance socket failed: ") +
                             std::strerror(errno));

  std::string name = abstract_lease_name(application_id);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (name.size() >= sizeof(address.sun_path)) {
    ::close(fd);
    throw std::runtime_error("single-instance lease name exceeds the address limit");
  }
  std::memcpy(address.sun_path, name.data(), name.size());

  socklen_t address_size = static_cast<socklen_t>(
      sizeof(address) - sizeof(address.sun_path) + name.size());
  if (::bind(fd, reinterpret_cast<sockaddr const*>(&address), address_size) == 0) {
    if (::listen(fd, 8) != 0) {
      int saved = errno;
      ::close(fd);
      throw std::runtime_error(std::string("single-instance listen failed: ") +
                               std::strerror(saved));
    }
    socket_fd_ = fd;
    primary_ = true;
    return;
  }
  if (errno == EADDRINUSE) {
    // Another process owns the lease; this instance is a secondary.
    ::close(fd);
    primary_ = false;
    return;
  }
  int saved = errno;
  ::close(fd);
  throw std::runtime_error(std::string("single-instance bind failed: ") +
                           std::strerror(saved));
}

SingleInstanceLease::~SingleInstanceLease() {
  watching_.store(false);
  bool was_watching = watcher_.joinable();
  if (was_watching && wakeup_fd_ >= 0) {
    std::uint64_t const signal = 1;
    while (::write(wakeup_fd_, &signal, sizeof(signal)) < 0 && errno == EINTR) {}
  }
  if (was_watching) watcher_.join();
  if (socket_fd_ >= 0) {
    ::close(socket_fd_);
    socket_fd_ = -1;
  }
  if (wakeup_fd_ >= 0) {
    ::close(wakeup_fd_);
    wakeup_fd_ = -1;
  }
}

bool SingleInstanceLease::forward_arguments(
    std::vector<std::string> const& arguments) const {
  if (primary_)
    throw std::runtime_error("the primary instance cannot forward arguments");
  if (arguments.size() > 64) return false;
  for (auto const& argument : arguments) if (argument.size() > 4096) return false;
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) return false;

  std::string name = abstract_lease_name(application_id_);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, name.data(), name.size());
  socklen_t address_size = static_cast<socklen_t>(
      sizeof(address) - sizeof(address.sun_path) + name.size());

  if (::connect(fd, reinterpret_cast<sockaddr const*>(&address), address_size) !=
      0) {
    ::close(fd);
    return false;
  }

  try {
    auto deadline = Clock::now() + kActivationTimeout;
    write_size(fd, static_cast<std::uint32_t>(arguments.size()), deadline);
    for (std::string const& argument : arguments) {
      write_size(fd, static_cast<std::uint32_t>(argument.size()), deadline);
      if (!argument.empty()) send_all(fd, argument.data(), argument.size(), deadline);
    }
    // Wait for the primary's acknowledgement so a secondary only exits when
    // the activation actually landed.
    unsigned char acknowledgement = 0;
    if (wait_ready(fd, POLLIN, -1, deadline)) {
      ssize_t received = ::read(fd, &acknowledgement, 1);
      if (received == 1 && acknowledgement == 0x01) {
        ::close(fd);
        return true;
      }
    }
  } catch (...) {
    ::close(fd);
    return false;
  }
  ::close(fd);
  return false;
}

void SingleInstanceLease::set_activation_handler(ActivationHandler handler) {
  if (!primary_)
    throw std::runtime_error("only the primary instance can watch for activations");
  if (!handler) throw std::runtime_error("activation handler must not be empty");
  if (watcher_.joinable())
    throw std::runtime_error("activation handler is already installed");

  // eventfd has one owned descriptor, cannot raise SIGPIPE and wakes both
  // the listening poll and any partial-frame read.
  wakeup_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (wakeup_fd_ < 0)
    throw std::runtime_error(std::string("single-instance eventfd failed: ") +
                             std::strerror(errno));

  watching_.store(true);
  int listening_fd = socket_fd_;
  int wake_fd = wakeup_fd_;
  try {
    watcher_ = std::thread([this, listening_fd, wake_fd,
                          handler = std::move(handler)]() {
    while (watching_.load()) {
      pollfd watched[2]{{listening_fd, POLLIN, 0}, {wake_fd, POLLIN, 0}};
      int ready = ::poll(watched, 2, -1);
      if (ready <= 0) {
        if (errno == EINTR) continue;
        break;
      }
      if (watched[1].revents != 0) break;  // Wakeup: the lease is shutting down.
      if (watched[0].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
      if (!(watched[0].revents & POLLIN)) continue;
      int connection = ::accept4(listening_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (connection < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        break;
      }
      // The abstract namespace has no permission bits, so any local process
      // can connect. Forwarded activations tell the primary which files and
      // URLs to open, which crosses a trust boundary when another user on a
      // shared machine injects them; require the peer to share our uid.
      ucred credentials{};
      socklen_t credentials_size = sizeof(credentials);
      if (::getsockopt(connection, SOL_SOCKET, SO_PEERCRED, &credentials,
                       &credentials_size) != 0 ||
          credentials.uid != ::geteuid()) {
        ::close(connection);
        continue;
      }
      try {
        auto arguments = read_arguments(connection, wake_fd);
        if (!watching_.load()) { ::close(connection); break; }
        unsigned char acknowledgement = 0x01;
        ssize_t unused = ::send(connection, &acknowledgement, 1, MSG_NOSIGNAL | MSG_DONTWAIT);
        (void)unused;
        handler(std::move(arguments));
      } catch (...) {
        // A malformed activation must not take the primary down.
      }
      ::close(connection);
    }
    watching_.store(false);
    });
  } catch (...) {
    watching_.store(false);
    ::close(wakeup_fd_);
    wakeup_fd_ = -1;
    throw;
  }
}



}  // namespace rivet::system
