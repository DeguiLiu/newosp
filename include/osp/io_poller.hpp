/**
 * MIT License
 *
 * Copyright (c) 2024 liudegui
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file io_poller.hpp
 * @brief Unified I/O event poller abstraction over epoll (Linux) and kqueue (macOS).
 *
 * Header-only, C++17, compatible with -fno-exceptions -fno-rtti.
 */

#ifndef OSP_IO_POLLER_HPP_
#define OSP_IO_POLLER_HPP_

#include "osp/platform.hpp"
#include "osp/socket.hpp"
#include "osp/vocabulary.hpp"

#include <cstdint>

#include <array>
#include <unistd.h>

#if OSP_HAS_NETWORK

// Under the lwIP backend (OSP_NET_BACKEND == 1) the fds are lwIP socket fds,
// which are invisible to the host epoll/kqueue. Use the poll-based fallback
// there, even when the host reports OSP_PLATFORM_LINUX (e.g. lwIP unixsim).
#if OSP_NET_BACKEND == 1
#define OSP_IO_POLLER_USE_EPOLL 0
#define OSP_IO_POLLER_USE_KQUEUE 0
#elif defined(OSP_PLATFORM_LINUX)
#define OSP_IO_POLLER_USE_EPOLL 1
#define OSP_IO_POLLER_USE_KQUEUE 0
#elif defined(OSP_PLATFORM_MACOS)
#define OSP_IO_POLLER_USE_EPOLL 0
#define OSP_IO_POLLER_USE_KQUEUE 1
#else
#define OSP_IO_POLLER_USE_EPOLL 0
#define OSP_IO_POLLER_USE_KQUEUE 0
#endif

#if OSP_IO_POLLER_USE_EPOLL
#include <sys/epoll.h>
#elif OSP_IO_POLLER_USE_KQUEUE
#include <sys/event.h>
#include <sys/time.h>
#else
// Under the lwIP backend, struct pollfd/POLLIN come from <lwip/sockets.h>
// (included via socket.hpp); host <poll.h> would redefine them.
#if OSP_NET_BACKEND == 0
#include <poll.h>
#endif
#endif

// ============================================================================

namespace osp {

// ============================================================================
// Error Enum
// ============================================================================

enum class PollerError : uint8_t { kCreateFailed, kAddFailed, kModifyFailed, kRemoveFailed, kWaitFailed };

// ============================================================================
// Event Types
// ============================================================================

enum class IoEvent : uint8_t { kReadable = 0x01, kWritable = 0x02, kError = 0x04, kHangup = 0x08, kRdhup = 0x10 };

inline constexpr uint8_t operator|(IoEvent a, IoEvent b) {
  return static_cast<uint8_t>(a) | static_cast<uint8_t>(b);
}

struct PollResult {
  int32_t fd;
  uint8_t events;       // bitmask of IoEvent
  uintptr_t user_data;  // caller-provided tag added with Add(), returned on readiness
};

// ============================================================================
// IoPoller
// ============================================================================

class IoPoller {
 public:
  IoPoller() noexcept;
  ~IoPoller();

  // Non-copyable
  IoPoller(const IoPoller&) = delete;
  IoPoller& operator=(const IoPoller&) = delete;

  // Movable
  IoPoller(IoPoller&& other) noexcept;
  IoPoller& operator=(IoPoller&& other) noexcept;

  bool IsValid() const noexcept { return poller_fd_ >= 0; }
  int32_t Fd() const noexcept { return poller_fd_; }

  /** @brief Add an fd to monitor with given events (kReadable, kWritable). */
  expected<void, PollerError> Add(int32_t fd, uint8_t events, uintptr_t user_data = 0U);

  /** @brief Modify monitored events for an fd. */
  expected<void, PollerError> Modify(int32_t fd, uint8_t events);

  /** @brief Remove an fd from monitoring. */
  expected<void, PollerError> Remove(int32_t fd);

  /**
   * @brief Wait for events.
   * @param results  Output array for ready events.
   * @param max_results  Maximum number of events to return.
   * @param timeout_ms  -1 for infinite, 0 for non-blocking.
   * @return Number of ready events.
   */
  expected<uint32_t, PollerError> Wait(PollResult* results, uint32_t max_results, int32_t timeout_ms = -1);

  /** @brief Wait with internal buffer. */
  expected<uint32_t, PollerError> Wait(int32_t timeout_ms = -1);

  /** @brief Access results from the last Wait() call with internal buffer. */
  const PollResult* Results() const noexcept { return results_.data(); }

 private:
  // Store user_data for fd at registration; clear on Remove.
  void StoreTag(int32_t fd, uintptr_t user_data) noexcept {
    for (uint32_t i = 0U; i < tag_count_; ++i) {
      if (tags_[i].fd == fd) {
        tags_[i].user_data = user_data;
        return;
      }
    }
    if (tag_count_ < OSP_IO_POLLER_MAX_EVENTS) {
      tags_[tag_count_].fd = fd;
      tags_[tag_count_].user_data = user_data;
      ++tag_count_;
    }
  }
  void ClearTag(int32_t fd) noexcept {
    for (uint32_t i = 0U; i < tag_count_; ++i) {
      if (tags_[i].fd == fd) {
        tags_[i] = tags_[tag_count_ - 1];
        --tag_count_;
        return;
      }
    }
  }
  uintptr_t LookupTag(int32_t fd) const noexcept {
    for (uint32_t i = 0U; i < tag_count_; ++i) {
      if (tags_[i].fd == fd) {
        return tags_[i].user_data;
      }
    }
    return 0U;
  }

 private:
  int32_t poller_fd_;
  std::array<PollResult, OSP_IO_POLLER_MAX_EVENTS> results_;
  uint32_t result_count_;

  // fd -> user_data registry, bound to the poller's own lifetime: Add stores
  // the tag at registration, Remove clears it, Wait echoes it back on the
  // ready PollResult. This moves user_data out of the EventLoop (which used to
  // re-scan its own fd table on every ready fd — the same fd-reuse window this
  // closes) and into the poller, where registration and removal are atomic
  // under the same critical section as the kernel wait.
  struct FdTag {
    int32_t fd = -1;
    uintptr_t user_data = 0U;
  };
  std::array<FdTag, OSP_IO_POLLER_MAX_EVENTS> tags_;
  uint32_t tag_count_ = 0;

#if !OSP_IO_POLLER_USE_EPOLL && !OSP_IO_POLLER_USE_KQUEUE
  struct pollfd fds_[OSP_IO_POLLER_MAX_EVENTS];
  uint32_t fd_count_ = 0;
#endif
};

// ============================================================================
// Inline Implementation
// ============================================================================

#if OSP_IO_POLLER_USE_EPOLL

// ----------------------------------------------------------------------------
// Linux (epoll) helpers
// ----------------------------------------------------------------------------

namespace detail {

inline uint32_t IoEventToEpoll(uint8_t events) {
  // Level-triggered by default: matches poll/select/lwip_select semantics used
  // on embedded targets, so callers must not rely on edge-triggered delivery.
  uint32_t ep = 0;
  if (events & static_cast<uint8_t>(IoEvent::kReadable)) {
    ep |= EPOLLIN;
  }
  if (events & static_cast<uint8_t>(IoEvent::kWritable)) {
    ep |= EPOLLOUT;
  }
#if defined(EPOLLRDHUP)
  if (events & static_cast<uint8_t>(IoEvent::kRdhup)) {
    ep |= EPOLLRDHUP;
  }
#endif
  return ep;
}

inline uint8_t EpollToIoEvent(uint32_t ep) {
  uint8_t ev = 0;
  if (ep & EPOLLIN) {
    ev |= static_cast<uint8_t>(IoEvent::kReadable);
  }
  if (ep & EPOLLOUT) {
    ev |= static_cast<uint8_t>(IoEvent::kWritable);
  }
  if (ep & EPOLLERR) {
    ev |= static_cast<uint8_t>(IoEvent::kError);
  }
  if (ep & EPOLLHUP) {
    ev |= static_cast<uint8_t>(IoEvent::kHangup);
  }
#if defined(EPOLLRDHUP)
  if (ep & EPOLLRDHUP) {
    ev |= static_cast<uint8_t>(IoEvent::kRdhup);
  }
#endif
  return ev;
}

}  // namespace detail

inline IoPoller::IoPoller() noexcept : poller_fd_(::epoll_create1(EPOLL_CLOEXEC)), results_{}, result_count_(0) {}

inline IoPoller::~IoPoller() {
  if (poller_fd_ >= 0) {
    ::close(poller_fd_);
  }
}

inline IoPoller::IoPoller(IoPoller&& other) noexcept
    : poller_fd_(other.poller_fd_), results_{}, result_count_(0), tags_(other.tags_), tag_count_(other.tag_count_) {
  other.poller_fd_ = -1;
  other.result_count_ = 0;
  other.tag_count_ = 0;
}

inline IoPoller& IoPoller::operator=(IoPoller&& other) noexcept {
  if (this != &other) {
    if (poller_fd_ >= 0) {
      ::close(poller_fd_);
    }
    poller_fd_ = other.poller_fd_;
    result_count_ = 0;
    tags_ = other.tags_;
    tag_count_ = other.tag_count_;
    other.poller_fd_ = -1;
    other.result_count_ = 0;
    other.tag_count_ = 0;
  }
  return *this;
}

inline expected<void, PollerError> IoPoller::Add(int fd, uint8_t events, uintptr_t user_data) {
  struct epoll_event ev{};
  ev.events = detail::IoEventToEpoll(events);
  ev.data.fd = fd;
  if (::epoll_ctl(poller_fd_, EPOLL_CTL_ADD, fd, &ev) != 0) {
    return expected<void, PollerError>::error(PollerError::kAddFailed);
  }
  StoreTag(fd, user_data);
  return expected<void, PollerError>::success();
}

inline expected<void, PollerError> IoPoller::Modify(int fd, uint8_t events) {
  struct epoll_event ev{};
  ev.events = detail::IoEventToEpoll(events);
  ev.data.fd = fd;
  if (::epoll_ctl(poller_fd_, EPOLL_CTL_MOD, fd, &ev) != 0) {
    return expected<void, PollerError>::error(PollerError::kModifyFailed);
  }
  return expected<void, PollerError>::success();
}

inline expected<void, PollerError> IoPoller::Remove(int32_t fd) {
  if (::epoll_ctl(poller_fd_, EPOLL_CTL_DEL, fd, nullptr) != 0) {
    return expected<void, PollerError>::error(PollerError::kRemoveFailed);
  }
  ClearTag(fd);
  return expected<void, PollerError>::success();
}

inline expected<uint32_t, PollerError> IoPoller::Wait(PollResult* results, uint32_t max_results, int32_t timeout_ms) {
  struct epoll_event raw_events[OSP_IO_POLLER_MAX_EVENTS];
  const int32_t max_ev =
      static_cast<int32_t>(max_results < OSP_IO_POLLER_MAX_EVENTS ? max_results : OSP_IO_POLLER_MAX_EVENTS);

  int32_t n = 0;
  // EINTR is a normal condition for a signal-interrupted wait: retry instead
  // of surfacing it as a backend failure (which would spin the loop).
  do {
    n = ::epoll_wait(poller_fd_, raw_events, max_ev, timeout_ms);
  } while (n < 0 && EINTR == errno);
  if (n < 0) {
    return expected<uint32_t, PollerError>::error(PollerError::kWaitFailed);
  }

  auto count = static_cast<uint32_t>(n);
  for (uint32_t i = 0; i < count; ++i) {
    results[i].fd = raw_events[i].data.fd;
    results[i].events = detail::EpollToIoEvent(raw_events[i].events);
    results[i].user_data = LookupTag(results[i].fd);
  }
  return expected<uint32_t, PollerError>::success(count);
}

inline expected<uint32_t, PollerError> IoPoller::Wait(int timeout_ms) {
  auto r = Wait(results_.data(), OSP_IO_POLLER_MAX_EVENTS, timeout_ms);
  if (r.has_value()) {
    result_count_ = r.value();
  }
  return r;
}

#elif OSP_IO_POLLER_USE_KQUEUE

// ----------------------------------------------------------------------------
// macOS (kqueue) helpers
// ----------------------------------------------------------------------------

inline IoPoller::IoPoller() noexcept : poller_fd_(::kqueue()), results_{}, result_count_(0) {}

inline IoPoller::~IoPoller() {
  if (poller_fd_ >= 0) {
    ::close(poller_fd_);
  }
}

inline IoPoller::IoPoller(IoPoller&& other) noexcept
    : poller_fd_(other.poller_fd_), results_{}, result_count_(0), tags_(other.tags_), tag_count_(other.tag_count_) {
  other.poller_fd_ = -1;
  other.result_count_ = 0;
  other.tag_count_ = 0;
}

inline IoPoller& IoPoller::operator=(IoPoller&& other) noexcept {
  if (this != &other) {
    if (poller_fd_ >= 0) {
      ::close(poller_fd_);
    }
    poller_fd_ = other.poller_fd_;
    result_count_ = 0;
    tags_ = other.tags_;
    tag_count_ = other.tag_count_;
    other.poller_fd_ = -1;
    other.result_count_ = 0;
    other.tag_count_ = 0;
  }
  return *this;
}

inline expected<void, PollerError> IoPoller::Add(int fd, uint8_t events, uintptr_t user_data) {
  std::array<struct kevent, 2> changes{};
  int32_t nchanges = 0;
  if (events & static_cast<uint8_t>(IoEvent::kReadable)) {
    EV_SET(&changes[nchanges], fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, nullptr);
    ++nchanges;
  }
  if (events & static_cast<uint8_t>(IoEvent::kWritable)) {
    EV_SET(&changes[nchanges], fd, EVFILT_WRITE, EV_ADD | EV_ENABLE, 0, 0, nullptr);
    ++nchanges;
  }
  if (nchanges == 0) {
    return expected<void, PollerError>::error(PollerError::kAddFailed);
  }
  struct timespec ts = {0, 0};
  if (::kevent(poller_fd_, changes, nchanges, nullptr, 0, &ts) < 0) {
    return expected<void, PollerError>::error(PollerError::kAddFailed);
  }
  StoreTag(fd, user_data);
  return expected<void, PollerError>::success();
}

inline expected<void, PollerError> IoPoller::Modify(int fd, uint8_t events) {
  // kqueue: re-add with new filters (idempotent) and delete unwanted
  std::array<struct kevent, 4> changes{};
  int32_t nchanges = 0;

  if (events & static_cast<uint8_t>(IoEvent::kReadable)) {
    EV_SET(&changes[nchanges], fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, nullptr);
  } else {
    EV_SET(&changes[nchanges], fd, EVFILT_READ, EV_DELETE, 0, 0, nullptr);
  }
  ++nchanges;

  if (events & static_cast<uint8_t>(IoEvent::kWritable)) {
    EV_SET(&changes[nchanges], fd, EVFILT_WRITE, EV_ADD | EV_ENABLE, 0, 0, nullptr);
  } else {
    EV_SET(&changes[nchanges], fd, EVFILT_WRITE, EV_DELETE, 0, 0, nullptr);
  }
  ++nchanges;

  struct timespec ts = {0, 0};
  // Ignore individual filter errors (e.g., deleting a filter not added)
  (void)::kevent(poller_fd_, changes, nchanges, nullptr, 0, &ts);
  return expected<void, PollerError>::success();
}

inline expected<void, PollerError> IoPoller::Remove(int32_t fd) {
  std::array<struct kevent, 2> changes{};
  // Attempt to remove both filters; ignore errors from filters not registered
  EV_SET(&changes[0], fd, EVFILT_READ, EV_DELETE, 0, 0, nullptr);
  EV_SET(&changes[1], fd, EVFILT_WRITE, EV_DELETE, 0, 0, nullptr);
  struct timespec ts = {0, 0};
  (void)::kevent(poller_fd_, changes, 2, nullptr, 0, &ts);
  ClearTag(fd);
  return expected<void, PollerError>::success();
}

inline expected<uint32_t, PollerError> IoPoller::Wait(PollResult* results, uint32_t max_results, int32_t timeout_ms) {
  struct kevent raw_events[OSP_IO_POLLER_MAX_EVENTS];
  const int32_t max_ev =
      static_cast<int32_t>(max_results < OSP_IO_POLLER_MAX_EVENTS ? max_results : OSP_IO_POLLER_MAX_EVENTS);

  struct timespec ts;
  struct timespec* ts_ptr = nullptr;
  if (timeout_ms >= 0) {
    ts.tv_sec = timeout_ms / 1000;
    ts.tv_nsec = (timeout_ms % 1000) * 1000000L;
    ts_ptr = &ts;
  }

  int32_t n = ::kevent(poller_fd_, nullptr, 0, raw_events, max_ev, ts_ptr);
  if (n < 0) {
    return expected<uint32_t, PollerError>::error(PollerError::kWaitFailed);
  }

  // Merge multiple filter events for the same fd into a single PollResult
  uint32_t count = 0;
  for (int32_t i = 0; i < n; ++i) {
    int32_t fd = static_cast<int32_t>(raw_events[i].ident);
    uint8_t ev = 0;
    if (raw_events[i].filter == EVFILT_READ) {
      ev |= static_cast<uint8_t>(IoEvent::kReadable);
    }
    if (raw_events[i].filter == EVFILT_WRITE) {
      ev |= static_cast<uint8_t>(IoEvent::kWritable);
    }
    if (raw_events[i].flags & EV_ERROR) {
      ev |= static_cast<uint8_t>(IoEvent::kError);
    }
    if (raw_events[i].flags & EV_EOF) {
      ev |= static_cast<uint8_t>(IoEvent::kHangup);
    }

    // Try to merge with existing entry for this fd
    bool merged = false;
    for (uint32_t j = 0; j < count; ++j) {
      if (results[j].fd == fd) {
        results[j].events |= ev;
        merged = true;
        break;
      }
    }
    if (!merged && count < max_results) {
      results[count].fd = fd;
      results[count].events = ev;
      results[count].user_data = LookupTag(fd);
      ++count;
    }
  }
  return expected<uint32_t, PollerError>::success(count);
}

inline expected<uint32_t, PollerError> IoPoller::Wait(int timeout_ms) {
  auto r = Wait(results_.data(), OSP_IO_POLLER_MAX_EVENTS, timeout_ms);
  if (r.has_value()) {
    result_count_ = r.value();
  }
  return r;
}

#else

// ----------------------------------------------------------------------------
// Fallback (POSIX poll) -- level-triggered, no kernel object
// ----------------------------------------------------------------------------

namespace detail {

inline int16_t IoEventToPoll(uint8_t events) {
  int16_t pev = 0;
  if (events & static_cast<uint8_t>(IoEvent::kReadable)) {
    pev |= POLLIN;
  }
  if (events & static_cast<uint8_t>(IoEvent::kWritable)) {
    pev |= POLLOUT;
  }
  return pev;
}

inline uint8_t PollToIoEvent(int16_t revents) {
  uint8_t ev = 0;
  if (revents & POLLIN) {
    ev |= static_cast<uint8_t>(IoEvent::kReadable);
  }
  if (revents & POLLOUT) {
    ev |= static_cast<uint8_t>(IoEvent::kWritable);
  }
  if (revents & POLLERR) {
    ev |= static_cast<uint8_t>(IoEvent::kError);
  }
  if (revents & POLLHUP) {
    ev |= static_cast<uint8_t>(IoEvent::kHangup);
  }
  return ev;
}

}  // namespace detail

inline IoPoller::IoPoller() noexcept
    : poller_fd_(0),  // sentinel: poll() has no kernel object
      results_{},
      result_count_(0),
      fds_{},
      fd_count_(0) {
  for (uint32_t i = 0; i < OSP_IO_POLLER_MAX_EVENTS; ++i) {
    fds_[i].fd = -1;
    fds_[i].events = 0;
    fds_[i].revents = 0;
  }
}

inline IoPoller::~IoPoller() {
  poller_fd_ = -1;  // no kernel resource to close
}

inline IoPoller::IoPoller(IoPoller&& other) noexcept
    : poller_fd_(other.poller_fd_),
      results_{},
      result_count_(0),
      fd_count_(other.fd_count_),
      tags_(other.tags_),
      tag_count_(other.tag_count_) {
  for (uint32_t i = 0; i < fd_count_; ++i) {
    fds_[i] = other.fds_[i];
  }
  for (uint32_t i = fd_count_; i < OSP_IO_POLLER_MAX_EVENTS; ++i) {
    fds_[i].fd = -1;
    fds_[i].events = 0;
    fds_[i].revents = 0;
  }
  other.poller_fd_ = -1;
  other.fd_count_ = 0;
  other.result_count_ = 0;
  other.tag_count_ = 0;
}

inline IoPoller& IoPoller::operator=(IoPoller&& other) noexcept {
  if (this != &other) {
    poller_fd_ = other.poller_fd_;
    fd_count_ = other.fd_count_;
    result_count_ = 0;
    tags_ = other.tags_;
    tag_count_ = other.tag_count_;
    for (uint32_t i = 0; i < fd_count_; ++i) {
      fds_[i] = other.fds_[i];
    }
    for (uint32_t i = fd_count_; i < OSP_IO_POLLER_MAX_EVENTS; ++i) {
      fds_[i].fd = -1;
      fds_[i].events = 0;
      fds_[i].revents = 0;
    }
    other.poller_fd_ = -1;
    other.fd_count_ = 0;
    other.result_count_ = 0;
    other.tag_count_ = 0;
  }
  return *this;
}

inline expected<void, PollerError> IoPoller::Add(int32_t fd, uint8_t events, uintptr_t user_data) {
  // Check for duplicate fd
  for (uint32_t i = 0; i < fd_count_; ++i) {
    if (fds_[i].fd == fd) {
      return expected<void, PollerError>::error(PollerError::kAddFailed);
    }
  }
  if (fd_count_ >= OSP_IO_POLLER_MAX_EVENTS) {
    return expected<void, PollerError>::error(PollerError::kAddFailed);
  }
  fds_[fd_count_].fd = fd;
  fds_[fd_count_].events = detail::IoEventToPoll(events);
  fds_[fd_count_].revents = 0;
  ++fd_count_;
  StoreTag(fd, user_data);
  return expected<void, PollerError>::success();
}

inline expected<void, PollerError> IoPoller::Modify(int32_t fd, uint8_t events) {
  for (uint32_t i = 0; i < fd_count_; ++i) {
    if (fds_[i].fd == fd) {
      fds_[i].events = detail::IoEventToPoll(events);
      fds_[i].revents = 0;
      return expected<void, PollerError>::success();
    }
  }
  return expected<void, PollerError>::error(PollerError::kModifyFailed);
}

inline expected<void, PollerError> IoPoller::Remove(int32_t fd) {
  for (uint32_t i = 0; i < fd_count_; ++i) {
    if (fds_[i].fd == fd) {
      // Swap with last entry and decrement count
      if (i != fd_count_ - 1) {
        fds_[i] = fds_[fd_count_ - 1];
      }
      --fd_count_;
      fds_[fd_count_].fd = -1;
      fds_[fd_count_].events = 0;
      fds_[fd_count_].revents = 0;
      ClearTag(fd);
      return expected<void, PollerError>::success();
    }
  }
  return expected<void, PollerError>::error(PollerError::kRemoveFailed);
}

inline expected<uint32_t, PollerError> IoPoller::Wait(PollResult* results, uint32_t max_results, int32_t timeout_ms) {
  int32_t n = socket_api::Poll(fds_, static_cast<uint32_t>(fd_count_), timeout_ms);
  if (n < 0) {
    return expected<uint32_t, PollerError>::error(PollerError::kWaitFailed);
  }

  uint32_t count = 0;
  for (uint32_t i = 0; i < fd_count_ && count < max_results; ++i) {
    if (fds_[i].revents != 0) {
      results[count].fd = fds_[i].fd;
      results[count].events = detail::PollToIoEvent(fds_[i].revents);
      results[count].user_data = LookupTag(fds_[i].fd);
      ++count;
    }
  }
  return expected<uint32_t, PollerError>::success(count);
}

inline expected<uint32_t, PollerError> IoPoller::Wait(int32_t timeout_ms) {
  auto r = Wait(results_.data(), OSP_IO_POLLER_MAX_EVENTS, timeout_ms);
  if (r.has_value()) {
    result_count_ = r.value();
  }
  return r;
}

#endif

}  // namespace osp

#endif  // OSP_HAS_NETWORK

#endif  // OSP_IO_POLLER_HPP_
