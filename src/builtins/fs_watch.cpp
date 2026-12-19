#include "fs_watch.h"

#include "builtin_enum.h"
#include "builtins_internal.h"
#include "fiber.h"
#include "fs_api.h"
#include "path.h"
#include "task.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winnt.h>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#endif

namespace ski_fs_watch {
namespace {

namespace fs = ski::fs;

enum class event_type { create, modify, remove, rename, overflow };

const char *event_type_variant(event_type type) {
    switch (type) {
        case event_type::create: return "Create";
        case event_type::modify: return "Modify";
        case event_type::remove: return "Delete";
        case event_type::rename: return "Rename";
        case event_type::overflow: return "Overflow";
    }
    return "Modify";
}

struct watch_event {
    event_type type = event_type::modify;
    std::string path;
    std::string old_path;
    bool has_old_path = false;
    bool is_dir = false;
};

/* Match one path segment with the usual shell wildcards.  A backslash escapes
 * the next character; glob semantics stay inside a single segment. */
bool match_segment(const std::string &pattern, const std::string &text) {
    std::size_t p = 0;
    std::size_t t = 0;
    std::size_t star = std::string::npos;
    std::size_t star_text = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '\\' &&
            p + 1 < pattern.size()) {
            ++p;
            if (pattern[p] == text[t]) {
                ++p;
                ++t;
                continue;
            }
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            star_text = t;
            continue;
        } else if (p < pattern.size() && pattern[p] == '?') {
            ++p;
            ++t;
            continue;
        } else if (p < pattern.size() && pattern[p] == '[') {
            std::size_t end = p + 1;
            bool negate = false;
            if (end < pattern.size() &&
                (pattern[end] == '!' || pattern[end] == '^')) {
                negate = true;
                ++end;
            }
            bool matched = false;
            bool closed = false;
            while (end < pattern.size()) {
                if (pattern[end] == ']' && end > p + 1) {
                    closed = true;
                    ++end;
                    break;
                }
                char lo = pattern[end++];
                char hi = lo;
                if (end + 1 < pattern.size() && pattern[end] == '-' &&
                    pattern[end + 1] != ']') {
                    ++end;
                    hi = pattern[end++];
                }
                if ((unsigned char)text[t] >= (unsigned char)lo &&
                    (unsigned char)text[t] <= (unsigned char)hi)
                    matched = true;
            }
            if (closed && (matched != negate)) {
                p = end;
                ++t;
                continue;
            }
        } else if (p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
            continue;
        }
        if (star != std::string::npos) {
            p = star + 1;
            ++star_text;
            t = star_text;
            continue;
        }
        return false;
    }
    while (p < pattern.size() && pattern[p] == '*')
        ++p;
    if (p == pattern.size())
        return true;
    if (star != std::string::npos) {
        p = star + 1;
        t = star_text;
        while (t < text.size()) {
            if (match_segment(pattern.substr(p), text.substr(t)))
                return true;
            ++t;
        }
    }
    return false;
}

std::vector<std::string> split_segments(const std::string &path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < path.size()) {
        std::size_t end = path.find('/', start);
        if (end == std::string::npos) {
            parts.push_back(path.substr(start));
            break;
        }
        parts.push_back(path.substr(start, end - start));
        start = end + 1;
    }
    if (path.empty())
        parts.clear();
    return parts;
}

bool match_glob_recursive(const std::vector<std::string> &pattern,
                          const std::vector<std::string> &path,
                          std::size_t pi, std::size_t ti) {
    if (pi == pattern.size())
        return ti == path.size();
    if (pattern[pi] == "**") {
        for (std::size_t next = ti; next <= path.size(); ++next)
            if (match_glob_recursive(pattern, path, pi + 1, next))
                return true;
        return false;
    }
    if (ti == path.size() || !match_segment(pattern[pi], path[ti]))
        return false;
    return match_glob_recursive(pattern, path, pi + 1, ti + 1);
}

bool match_glob(const std::string &pattern, const std::string &relative) {
    if (pattern.empty())
        return true;
    std::string normalized = relative;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    return match_glob_recursive(split_segments(pattern),
                                split_segments(normalized), 0, 0);
}

std::string generic_name(const std::string &name) {
    std::string result = name;
    std::replace(result.begin(), result.end(), '\\', '/');
    return result;
}

#if defined(__APPLE__)
std::string relative_to_root(const std::string &root,
                             const std::string &absolute) {
    std::string normalized_root = generic_name(root);
    std::string normalized_path = generic_name(absolute);
    while (normalized_root.size() > 1 && normalized_root.back() == '/')
        normalized_root.pop_back();
    if (normalized_path == normalized_root)
        return "";
    if (normalized_path.size() > normalized_root.size() &&
        normalized_path.compare(0, normalized_root.size(),
                                normalized_root) == 0 &&
        normalized_path[normalized_root.size()] == '/')
        return normalized_path.substr(normalized_root.size() + 1);
    std::size_t slash = normalized_path.rfind('/');
    return slash == std::string::npos ? normalized_path
                                      : normalized_path.substr(slash + 1);
}
#endif

class watcher_state;

class platform_backend {
  public:
    virtual ~platform_backend() = default;
    virtual bool start(watcher_state &state, const fs::path &watch_root,
                       bool recursive, std::string &error,
                       const char *&kind) = 0;
    virtual void stop() = 0;
};

#if defined(__linux__)
const char *errno_kind(int code) {
    if (code == ENOENT || code == ENOTDIR)
        return "fs.not_found";
    if (code == EACCES || code == EPERM)
        return "fs.permission";
    if (code == ENOSYS || code == EOPNOTSUPP || code == ENOTSUP)
        return "fs.watch_unsupported";
    return "fs.watch_error";
}

std::string errno_message(const char *action, int code) {
    return std::string(action) + " failed (errno " + std::to_string(code) + ")";
}
#endif

class watcher_state : public std::enable_shared_from_this<watcher_state> {
  public:
    watcher_state(fs::path target, fs::path watch_root, bool watch_file,
                  std::string file_name, bool recursive, std::string filter,
                  long long timeout_ms)
        : target_(std::move(target)), watch_root_(std::move(watch_root)),
          watch_file_(watch_file), file_name_(std::move(file_name)),
          recursive_(recursive), filter_(std::move(filter)),
          default_timeout_ms_(timeout_ms) {}

    ~watcher_state() { close(); }

    watcher_state(const watcher_state &) = delete;
    watcher_state &operator=(const watcher_state &) = delete;

    bool start(std::string &error, const char *&kind) {
        std::unique_ptr<platform_backend> backend = make_backend();
        if (!backend) {
            kind = "fs.watch_unsupported";
            error = "file watching is not supported on this platform";
            return false;
        }
        if (!backend->start(*this, watch_root_, recursive_, error, kind))
            return false;
        {
            std::lock_guard<std::mutex> guard(close_mutex_);
            backend_ = std::move(backend);
            closed_ = false;
        }
        return true;
    }

    bool close() {
        std::unique_ptr<platform_backend> backend;
        {
            std::lock_guard<std::mutex> guard(close_mutex_);
            if (closed_)
                return true;
            closed_ = true;
            closing_ = true;
            backend = std::move(backend_);
        }
        condition_.notify_all();
        if (backend)
            backend->stop();
        return true;
    }

    bool closed() const {
        std::lock_guard<std::mutex> guard(close_mutex_);
        return closed_;
    }

    long long default_timeout_ms() const { return default_timeout_ms_; }

    bool closing() const { return closing_.load(); }

    const fs::path &watch_root() const { return watch_root_; }

    bool watch_file() const { return watch_file_; }

    bool accepts(const std::string &relative) const {
        const std::string name = generic_name(relative);
        if (watch_file_)
            return name == file_name_;
        return match_glob(filter_, name);
    }

    bool accepts_either(const std::string &relative,
                        const std::string &old_relative) const {
        if (accepts(relative) || (!old_relative.empty() && accepts(old_relative)))
            return true;
        return false;
    }

    std::string absolute_path(const std::string &relative) const {
        if (watch_file_)
            return ski::path_to_utf8(target_);
        fs::path combined = watch_root_ / ski::path_from_utf8(relative);
        std::error_code ec;
        fs::path absolute = fs::absolute(combined, ec);
        if (!ec)
            return ski::path_to_utf8(absolute.lexically_normal());
        return ski::path_to_utf8(combined);
    }

    void emit(event_type type, const std::string &relative, bool is_dir,
              const std::string &old_relative = std::string(),
              bool has_old = false) {
        if (closing_.load())
            return;
        const std::string name = generic_name(relative);
        const std::string old_name = generic_name(old_relative);
        if (type != event_type::overflow && !accepts_either(name, old_name))
            return;
        watch_event event;
        event.type = type;
        event.path = absolute_path(name);
        event.is_dir = is_dir;
        if (has_old) {
            event.has_old_path = true;
            event.old_path = absolute_path(old_name);
        }
        push_event(std::move(event));
    }

    void emit_overflow() {
        if (closing_.load())
            return;
        watch_event event;
        event.type = event_type::overflow;
        event.path = ski::path_to_utf8(watch_root_);
        push_event(std::move(event));
    }

    bool collect(long long timeout_ms, std::vector<watch_event> &out) {
        std::unique_lock<std::mutex> guard(mutex_);
        const auto deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
        if (timeout_ms > 0) {
            condition_.wait_until(guard, deadline,
                                  [this] { return !events_.empty() || closed(); });
        }
        while (true) {
            while (!events_.empty()) {
                out.push_back(std::move(events_.front()));
                events_.pop_front();
            }
            if (timeout_ms <= 0 || closed())
                break;
            /* Backends may deliver one burst in several callbacks (FSEvents
             * does); give follow-up events a short window before returning. */
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
                break;
            const auto settle_deadline = std::min(
                deadline, now + std::chrono::milliseconds(20));
            condition_.wait_until(guard, settle_deadline,
                                  [this] { return !events_.empty() || closed(); });
            if (events_.empty())
                break;
        }
        return true;
    }

    bool has_events() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return !events_.empty() || closed();
    }

  private:
    static std::unique_ptr<platform_backend> make_backend();

    void push_event(watch_event event) {
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (!events_.empty()) {
                const watch_event &last = events_.back();
                if (last.type == event.type && last.path == event.path &&
                    last.is_dir == event.is_dir &&
                    last.has_old_path == event.has_old_path &&
                    last.old_path == event.old_path)
                    return;
            }
            events_.push_back(std::move(event));
        }
        condition_.notify_all();
    }

    fs::path target_;
    fs::path watch_root_;
    bool watch_file_ = false;
    std::string file_name_;
    bool recursive_ = false;
    std::string filter_;
    long long default_timeout_ms_ = 5000;

    mutable std::mutex close_mutex_;
    bool closed_ = true;
    std::atomic<bool> closing_{false};
    std::unique_ptr<platform_backend> backend_;

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<watch_event> events_;
};

#if defined(_WIN32)

class win_backend final : public platform_backend {
  public:
    ~win_backend() override { stop(); }

    bool start(watcher_state &state, const fs::path &watch_root,
               bool recursive, std::string &error,
               const char *&kind) override {
        state_ = &state;
        recursive_ = recursive;
        std::wstring wide;
        if (!platform_utf8_to_wide(ski::path_to_utf8(watch_root), wide)) {
            kind = "fs.invalid_path";
            error = "watch path is not valid UTF-8";
            return false;
        }
        directory_ = CreateFileW(
            wide.c_str(), FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (directory_ == INVALID_HANDLE_VALUE) {
            const DWORD code = GetLastError();
            kind = windows_kind(code);
            error = "cannot open watch directory (Windows error " +
                    std::to_string(code) + ")";
            directory_ = nullptr;
            return false;
        }
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        io_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stop_event_ || !io_event_) {
            const DWORD code = GetLastError();
            kind = "fs.watch_error";
            error = "cannot create watch cancel event (Windows error " +
                    std::to_string(code) + ")";
            stop();
            return false;
        }
        overlapped_ = {};
        overlapped_.hEvent = io_event_;
        buffer_.assign(64 * 1024, 0);
        worker_ = std::thread([this] { run(); });
        std::unique_lock<std::mutex> guard(ready_mutex_);
        ready_cv_.wait(guard, [this] { return ready_; });
        return true;
    }

    void stop() override {
        if (stop_event_)
            SetEvent(stop_event_);
        if (worker_.joinable())
            worker_.join();
        if (directory_ && directory_ != INVALID_HANDLE_VALUE) {
            CancelIo(directory_);
            CloseHandle(directory_);
        }
        directory_ = nullptr;
        if (io_event_)
            CloseHandle(io_event_);
        if (stop_event_)
            CloseHandle(stop_event_);
        io_event_ = nullptr;
        stop_event_ = nullptr;
        state_ = nullptr;
    }

  private:
    static const char *windows_kind(DWORD code) {
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ||
            code == ERROR_NO_MORE_FILES)
            return "fs.not_found";
        if (code == ERROR_ACCESS_DENIED || code == ERROR_PRIVILEGE_NOT_HELD)
            return "fs.permission";
        if (code == ERROR_INVALID_PARAMETER || code == ERROR_INVALID_NAME ||
            code == ERROR_BAD_PATHNAME)
            return "fs.invalid_path";
        if (code == ERROR_NOT_SUPPORTED || code == ERROR_INVALID_FUNCTION ||
            code == ERROR_CALL_NOT_IMPLEMENTED)
            return "fs.watch_unsupported";
        return "fs.watch_error";
    }

    void signal_ready() {
        {
            std::lock_guard<std::mutex> guard(ready_mutex_);
            ready_ = true;
        }
        ready_cv_.notify_all();
    }

    bool is_directory_entry(const std::string &relative, bool known) {
        if (known)
            return true;
        if (known_dirs_.count(relative) != 0)
            return true;
        std::error_code ec;
        fs::path candidate = state_->watch_root() /
                             ski::path_from_utf8(relative);
        const bool directory = fs::is_directory(candidate, ec);
        if (!ec && directory)
            known_dirs_.insert(relative);
        else if (ec || !directory)
            known_dirs_.erase(relative);
        return directory;
    }

    void flush_pending() {
        if (pending_old_.empty())
            return;
        const std::string old_name = pending_old_;
        pending_old_.clear();
        state_->emit(event_type::remove, old_name, pending_old_is_dir_);
    }

    void run() {
        const DWORD flags =
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
            FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
            FILE_NOTIFY_CHANGE_LAST_WRITE;
        while (state_ && !state_->closing()) {
            DWORD bytes = 0;
            ResetEvent(io_event_);
            BOOL ok = ReadDirectoryChangesW(
                directory_, buffer_.data(), (DWORD)buffer_.size(),
                recursive_ ? TRUE : FALSE, flags, &bytes, &overlapped_,
                nullptr);
            if (!ok && GetLastError() != ERROR_IO_PENDING) {
                state_->emit_overflow();
                signal_ready();
                break;
            }
            signal_ready();
            HANDLE waits[2] = {stop_event_, io_event_};
            const DWORD wait =
                WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED ||
                (wait >= WAIT_ABANDONED_0 &&
                 wait <= WAIT_ABANDONED_0 + 1))
                break;
            DWORD transferred = 0;
            if (!GetOverlappedResult(directory_, &overlapped_, &transferred,
                                     TRUE)) {
                const DWORD code = GetLastError();
                if (code == ERROR_OPERATION_ABORTED)
                    break;
                state_->emit_overflow();
                continue;
            }
            if (transferred == 0)
                continue;
            std::size_t offset = 0;
            while (offset + sizeof(FILE_NOTIFY_INFORMATION) <= transferred) {
                auto *info = reinterpret_cast<FILE_NOTIFY_INFORMATION *>(
                    buffer_.data() + offset);
                std::wstring wide(info->FileName,
                                  info->FileNameLength / sizeof(wchar_t));
                std::string utf8;
                if (!platform_wide_to_utf8(wide, utf8))
                    utf8.clear();
                const std::string name = generic_name(utf8);
                switch (info->Action) {
                    case FILE_ACTION_ADDED: {
                        flush_pending();
                        const bool dir = is_directory_entry(name, false);
                        state_->emit(event_type::create, name, dir);
                        break;
                    }
                    case FILE_ACTION_REMOVED: {
                        flush_pending();
                        const bool dir = is_directory_entry(name, true);
                        state_->emit(event_type::remove, name, dir);
                        known_dirs_.erase(name);
                        break;
                    }
                    case FILE_ACTION_MODIFIED: {
                        flush_pending();
                        const bool dir = is_directory_entry(name, false);
                        state_->emit(event_type::modify, name, dir);
                        break;
                    }
                    case FILE_ACTION_RENAMED_OLD_NAME:
                        flush_pending();
                        pending_old_ = name;
                        pending_old_is_dir_ = is_directory_entry(name, true);
                        known_dirs_.erase(name);
                        break;
                    case FILE_ACTION_RENAMED_NEW_NAME: {
                        const bool dir = is_directory_entry(name, false);
                        if (pending_old_.empty()) {
                            state_->emit(event_type::create, name, dir);
                        } else {
                            state_->emit(event_type::rename, name, dir,
                                         pending_old_, true);
                            pending_old_.clear();
                        }
                        break;
                    }
                    default:
                        break;
                }
                if (info->NextEntryOffset == 0)
                    break;
                offset += info->NextEntryOffset;
            }
            flush_pending();
        }
    }

    watcher_state *state_ = nullptr;
    bool recursive_ = false;
    HANDLE directory_ = nullptr;
    HANDLE stop_event_ = nullptr;
    HANDLE io_event_ = nullptr;
    OVERLAPPED overlapped_ = {};
    std::vector<char> buffer_;
    std::thread worker_;
    std::mutex ready_mutex_;
    std::condition_variable ready_cv_;
    bool ready_ = false;
    std::unordered_set<std::string> known_dirs_;
    std::string pending_old_;
    bool pending_old_is_dir_ = false;
};

#elif defined(__linux__)

class linux_backend final : public platform_backend {
  public:
    ~linux_backend() override { stop(); }

    bool start(watcher_state &state, const fs::path &watch_root,
               bool recursive, std::string &error,
               const char *&kind) override {
        state_ = &state;
        recursive_ = recursive;
        fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (fd_ < 0) {
            kind = errno_kind(errno);
            error = errno_message("inotify_init1", errno);
            state_ = nullptr;
            return false;
        }
        if (pipe2(stop_pipe_, O_CLOEXEC | O_NONBLOCK) < 0) {
            const int code = errno;
            close(fd_);
            fd_ = -1;
            kind = errno_kind(code);
            error = errno_message("pipe2", code);
            state_ = nullptr;
            return false;
        }
        const std::uint32_t mask =
            IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MODIFY | IN_ATTRIB |
            IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF |
            IN_Q_OVERFLOW | IN_IGNORED;
        if (!add_watch(watch_root, std::string(), mask, true)) {
            const int code = errno;
            kind = errno_kind(code);
            error = errno_message("inotify_add_watch", code);
            stop();
            return false;
        }
        if (recursive_) {
            std::error_code ec;
            for (fs::recursive_directory_iterator it(
                     watch_root, fs::directory_options::skip_permission_denied,
                     ec),
                 end;
                 it != end && !ec; it.increment(ec)) {
                if (!it->is_directory(ec) || ec)
                    continue;
                const std::string relative = ski::path_to_utf8_generic(
                    fs::relative(it->path(), watch_root, ec));
                if (!ec && !relative.empty())
                    add_watch(it->path(), relative, mask, false);
            }
        }
        worker_ = std::thread([this] { run(); });
        return true;
    }

    void stop() override {
        if (stop_pipe_[1] >= 0) {
            const char byte = 1;
            /* Wake the poll loop; retry if a signal interrupts the write. */
            while (write(stop_pipe_[1], &byte, 1) < 0 && errno == EINTR) {
            }
        }
        if (worker_.joinable())
            worker_.join();
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
        for (int fd : stop_pipe_)
            if (fd >= 0)
                close(fd);
        stop_pipe_[0] = stop_pipe_[1] = -1;
        watch_dirs_.clear();
        state_ = nullptr;
    }

  private:
    bool add_watch(const fs::path &directory, const std::string &relative,
                   std::uint32_t mask, bool report_error) {
        const std::string native = ski::path_to_utf8(directory);
        const int wd = inotify_add_watch(fd_, native.c_str(), mask);
        if (wd < 0)
            return false;
        watch_dirs_[wd] = relative;
        (void)report_error;
        return true;
    }

    void flush_pending() {
        if (pending_old_.empty())
            return;
        const std::string old_name = pending_old_;
        pending_old_.clear();
        state_->emit(event_type::remove, old_name, pending_old_is_dir_);
    }

    void run() {
        std::vector<char> buffer(64 * 1024);
        while (state_ && !state_->closing()) {
            struct pollfd fds[2];
            fds[0].fd = fd_;
            fds[0].events = POLLIN;
            fds[0].revents = 0;
            fds[1].fd = stop_pipe_[0];
            fds[1].events = POLLIN;
            fds[1].revents = 0;
            const int ready = poll(fds, 2, 1000);
            if (ready < 0) {
                if (errno == EINTR)
                    continue;
                state_->emit_overflow();
                break;
            }
            if (ready == 0)
                continue;
            if (fds[1].revents & POLLIN)
                break;
            if (!(fds[0].revents & POLLIN))
                continue;
            const ssize_t length = read(fd_, buffer.data(), buffer.size());
            if (length < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;
                state_->emit_overflow();
                break;
            }
            std::size_t offset = 0;
            while (offset + sizeof(struct inotify_event) <=
                   (std::size_t)length) {
                auto *event = reinterpret_cast<struct inotify_event *>(
                    buffer.data() + offset);
                auto it = watch_dirs_.find(event->wd);
                const std::string directory =
                    it == watch_dirs_.end() ? std::string() : it->second;
                std::string name;
                if (event->len > 0)
                    name.assign(event->name,
                                ::strnlen(event->name, event->len));
                const std::string relative =
                    directory.empty() ? name : directory + "/" + name;
                const bool is_dir = (event->mask & IN_ISDIR) != 0;
                if (event->mask & IN_Q_OVERFLOW) {
                    flush_pending();
                    state_->emit_overflow();
                }
                if (event->mask & IN_IGNORED) {
                    watch_dirs_.erase(event->wd);
                    offset += sizeof(struct inotify_event) + event->len;
                    continue;
                }
                if (event->mask & IN_CREATE) {
                    flush_pending();
                    state_->emit(event_type::create, relative, is_dir);
                    if (recursive_ && is_dir && !name.empty()) {
                        fs::path child =
                            state_->watch_root() /
                            ski::path_from_utf8(relative);
                        add_watch(child, relative, watched_mask(), false);
                    }
                } else if (event->mask & IN_MOVED_FROM) {
                    flush_pending();
                    pending_old_ = relative;
                    pending_old_is_dir_ = is_dir;
                } else if (event->mask & IN_MOVED_TO) {
                    if (pending_old_.empty()) {
                        state_->emit(event_type::create, relative, is_dir);
                    } else {
                        state_->emit(event_type::rename, relative, is_dir,
                                     pending_old_, true);
                        pending_old_.clear();
                    }
                    if (recursive_ && is_dir && !name.empty()) {
                        fs::path child =
                            state_->watch_root() /
                            ski::path_from_utf8(relative);
                        add_watch(child, relative, watched_mask(), false);
                    }
                } else if (event->mask & IN_MODIFY ||
                           event->mask & IN_ATTRIB ||
                           event->mask & IN_CLOSE_WRITE) {
                    flush_pending();
                    state_->emit(event_type::modify, relative, is_dir);
                } else if (event->mask & IN_DELETE ||
                           event->mask & IN_DELETE_SELF) {
                    flush_pending();
                    state_->emit(event_type::remove, relative, is_dir);
                } else if (event->mask & IN_MOVE_SELF) {
                    flush_pending();
                    state_->emit(event_type::rename, relative, is_dir,
                                 relative, true);
                }
                offset += sizeof(struct inotify_event) + event->len;
            }
            flush_pending();
        }
    }

    static std::uint32_t watched_mask() {
        return IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MODIFY |
               IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO |
               IN_MOVE_SELF | IN_Q_OVERFLOW | IN_IGNORED;
    }

    watcher_state *state_ = nullptr;
    bool recursive_ = false;
    int fd_ = -1;
    int stop_pipe_[2] = {-1, -1};
    std::thread worker_;
    std::unordered_map<int, std::string> watch_dirs_;
    std::string pending_old_;
    bool pending_old_is_dir_ = false;
};

#elif defined(__APPLE__)

class mac_backend final : public platform_backend {
  public:
    ~mac_backend() override { stop(); }

    bool start(watcher_state &state, const fs::path &watch_root,
               bool recursive, std::string &error,
               const char *&kind) override {
        recursive_ = recursive;
        state_ = &state;
        root_ = ski::path_to_utf8_generic(watch_root);
        while (root_.size() > 1 && root_.back() == '/')
            root_.pop_back();
        /* FSEvents reports canonical paths (e.g. /private/var for /var), so
         * resolve symlinks in the root before comparing prefixes. */
        {
            std::error_code ec;
            const fs::path canonical = fs::canonical(watch_root, ec);
            if (!ec)
                root_ = ski::path_to_utf8_generic(canonical);
        }
        CFStringRef path = CFStringCreateWithCString(
            kCFAllocatorDefault, root_.c_str(), kCFStringEncodingUTF8);
        if (!path) {
            kind = "fs.watch_error";
            error = "cannot allocate FSEvents path";
            state_ = nullptr;
            return false;
        }
        const void *values[] = {path};
        CFArrayRef paths = CFArrayCreate(kCFAllocatorDefault, values, 1,
                                         &kCFTypeArrayCallBacks);
        CFRelease(path);
        if (!paths) {
            kind = "fs.watch_error";
            error = "cannot allocate FSEvents path array";
            state_ = nullptr;
            return false;
        }
        FSEventStreamContext context = {};
        context.info = this;
        stream_ = FSEventStreamCreate(
            kCFAllocatorDefault, &mac_backend::on_events, &context, paths,
            kFSEventStreamEventIdSinceNow, 0.0,
            kFSEventStreamCreateFlagFileEvents |
                kFSEventStreamCreateFlagNoDefer |
                kFSEventStreamCreateFlagWatchRoot);
        CFRelease(paths);
        if (!stream_) {
            kind = "fs.watch_unsupported";
            error = "FSEvents stream creation failed";
            state_ = nullptr;
            return false;
        }
        queue_ = dispatch_queue_create("ski.fs.watch", DISPATCH_QUEUE_SERIAL);
        if (!queue_) {
            kind = "fs.watch_error";
            error = "cannot create FSEvents dispatch queue";
            FSEventStreamRelease(stream_);
            stream_ = nullptr;
            state_ = nullptr;
            return false;
        }
        FSEventStreamSetDispatchQueue(stream_, queue_);
        if (!FSEventStreamStart(stream_)) {
            kind = "fs.watch_error";
            error = "cannot start FSEvents stream";
            FSEventStreamSetDispatchQueue(stream_, nullptr);
            FSEventStreamRelease(stream_);
            stream_ = nullptr;
            dispatch_release(queue_);
            queue_ = nullptr;
            state_ = nullptr;
            return false;
        }
        return true;
    }

    void stop() override {
        if (stream_) {
            FSEventStreamStop(stream_);
            FSEventStreamInvalidate(stream_);
            FSEventStreamSetDispatchQueue(stream_, nullptr);
            FSEventStreamRelease(stream_);
            stream_ = nullptr;
        }
        if (queue_) {
            dispatch_release(queue_);
            queue_ = nullptr;
        }
        state_ = nullptr;
    }

  private:
    static void on_events(ConstFSEventStreamRef, void *info, std::size_t count,
                          void *paths, const FSEventStreamEventFlags flags[],
                          const FSEventStreamEventId[]) {
        auto *backend = static_cast<mac_backend *>(info);
        if (!backend || !backend->state_ || !paths)
            return;
        char **event_paths = static_cast<char **>(paths);
        for (std::size_t i = 0; i < count; ++i) {
            const FSEventStreamEventFlags f = flags[i];
            if (f & (kFSEventStreamEventFlagMustScanSubDirs |
                     kFSEventStreamEventFlagUserDropped |
                     kFSEventStreamEventFlagKernelDropped)) {
                backend->state_->emit_overflow();
                continue;
            }
            if (!event_paths[i])
                continue;
            const std::string absolute = event_paths[i];
            const std::string relative =
                relative_to_root(backend->root_, absolute);
            /* FSEvents also reports the watched directory itself; only
             * changes inside it are interesting for directory watches. */
            if (relative.empty() && !backend->state_->watch_file())
                continue;
            if (!backend->recursive_ &&
                relative.find('/') != std::string::npos &&
                !backend->state_->watch_file())
                continue;
            const bool is_dir = (f & kFSEventStreamEventFlagItemIsDir) != 0;
            event_type type = event_type::modify;
            if (f & kFSEventStreamEventFlagItemRemoved)
                type = event_type::remove;
            else if (f & kFSEventStreamEventFlagItemRenamed)
                type = event_type::rename;
            else if (f & kFSEventStreamEventFlagItemCreated)
                type = event_type::create;
            else if (f & (kFSEventStreamEventFlagItemModified |
                          kFSEventStreamEventFlagItemInodeMetaMod |
                          kFSEventStreamEventFlagItemChangeOwner))
                type = event_type::modify;
            if (type == event_type::rename)
                backend->state_->emit(type, relative, is_dir, relative, true);
            else
                backend->state_->emit(type, relative, is_dir);
        }
    }

    watcher_state *state_ = nullptr;
    bool recursive_ = false;
    std::string root_;
    FSEventStreamRef stream_ = nullptr;
    dispatch_queue_t queue_ = nullptr;
};

#else

class unsupported_backend final : public platform_backend {
  public:
    bool start(watcher_state &, const fs::path &, bool, std::string &error,
               const char *&kind) override {
        kind = "fs.watch_unsupported";
        error = "file watching is not supported on this platform";
        return false;
    }
    void stop() override {}
};

#endif

std::unique_ptr<platform_backend> watcher_state::make_backend() {
#if defined(_WIN32)
    return std::make_unique<win_backend>();
#elif defined(__linux__)
    return std::make_unique<linux_backend>();
#elif defined(__APPLE__)
    return std::make_unique<mac_backend>();
#else
    return std::make_unique<unsupported_backend>();
#endif
}

} // namespace

namespace {

std::string describe_watcher(const void *data) {
    const auto *state = static_cast<const watcher_state *>(data);
    if (!state || state->closed())
        return "<fs watcher: closed>";
    return "<fs watcher>";
}

bool watcher_timeout_arg(const std::vector<value_t *> &args,
                         long long fallback, long long &timeout_ms) {
    timeout_ms = fallback;
    if (args.empty())
        return true;
    if (args.size() != 1 || !args[0] || args[0]->type != T_int) {
        ski_fs::raise_error("fs.invalid_option",
                              "watcher.events expects an optional int timeout");
        return false;
    }
    timeout_ms = ((int_value_t *)args[0])->value;
    if (timeout_ms < 0) {
        ski_fs::raise_error("fs.invalid_option",
                              "watcher timeout must be non-negative");
        return false;
    }
    return true;
}

value_t *event_dict(const watch_event &event) {
    dict_value_t *dict = newdictval();
    value_t *type_value = builtin_enum_value(
        "std.fs", "WatchEventType", event_type_variant(event.type));
    if (!type_value) {
        freeval((value_t *)dict);
        return nullptr;
    }
    dict_append_item(dict, newstrval("type"), type_value);
    dict_append_item(dict, newstrval("path"),
                     newstrval(event.path.c_str()));
    if (event.has_old_path)
        dict_append_item(dict, newstrval("old_path"),
                         newstrval(event.old_path.c_str()));
    dict_append_item(dict, newstrval("is_dir"), newboolval(event.is_dir));
    return (value_t *)dict;
}

value_t *event_list(const std::vector<watch_event> &events) {
    list_value_t *list = newlistval();
    list->payload->items.reserve(events.size());
    for (const watch_event &event : events) {
        value_t *item = event_dict(event);
        if (item)
            list->payload->items.push_back(item);
    }
    return (value_t *)list;
}

value_t *collect_events(watcher_state *state, long long timeout_ms) {
    std::vector<watch_event> events;
    if (state)
        state->collect(timeout_ms, events);
    return event_list(events);
}

value_t *watcher_get_field_with_self(value_t *self, void *data,
                                     const char *name);

/* Present only so dynamic field lookup accepts the type; with_self is the
 * actual implementation and receives the receiver value. */
value_t *watcher_get_field(void *, const char *) { return nullptr; }

const native_type kFsWatcherType = {
    "watcher",
    describe_watcher,
    nullptr,
    watcher_get_field,
    nullptr,
    nullptr,
    watcher_get_field_with_self,
};

value_t *watcher_get_field_with_self(value_t *self, void *data,
                                     const char *name) {
    auto *state = static_cast<watcher_state *>(data);
    if (!state || !name) {
        ski_fs::raise_error("fs.watch_error", "watcher is closed");
        return nullptr;
    }
    auto keepalive = state->shared_from_this();
    auto method = [self](
                      std::function<value_t *(const std::vector<value_t *> &)>
                          body) {
        value_t *fn = newnativeval(std::move(body));
        native_add_child(fn, self);
        return fn;
    };
    if (std::strcmp(name, "events") == 0) {
        return method([state](const std::vector<value_t *> &args) {
            long long timeout_ms = 0;
            if (!watcher_timeout_arg(args, state->default_timeout_ms(),
                                     timeout_ms))
                return (value_t *)nullptr;
            return collect_events(state, timeout_ms);
        });
    }
    if (std::strcmp(name, "events_async") == 0) {
        return method([keepalive](const std::vector<value_t *> &args) {
            long long timeout_ms = 0;
            if (!watcher_timeout_arg(args, keepalive->default_timeout_ms(),
                                     timeout_ms))
                return (value_t *)nullptr;
            if (!async_require_fiber("std.fs.watch.events_async"))
                return (value_t *)nullptr;
            if (timeout_ms > 0)
                fiber_wait_for([keepalive] { return keepalive->has_events(); },
                               timeout_ms);
            return collect_events(keepalive.get(), 0);
        });
    }
    if (std::strcmp(name, "close") == 0) {
        return method([state](const std::vector<value_t *> &args) {
            if (!args.empty()) {
                ski_fs::raise_error("fs.invalid_option",
                                      "watcher.close expects no arguments");
                return (value_t *)nullptr;
            }
            return newboolval(state->close());
        });
    }
    ski_fs::raise_error("fs.watch_error",
                          std::string("watcher has no field ") + name);
    return nullptr;
}

value_t *call_fs_watch(int functype, const std::vector<value_t *> &args) {
    (void)functype;
    if (!ski_fs::check_arg_count(args, 1, 2))
        return nullptr;
    std::string path_text;
    if (!args[0] || args[0]->type != T_string) {
        ski_fs::raise_error("fs.invalid_path", "path must be a string");
        return nullptr;
    }
    path_text = ((string_value_t *)args[0])->value;
    if (path_text.empty() || !ski::is_valid_utf8(path_text)) {
        ski_fs::raise_error("fs.invalid_path", "path is empty or invalid");
        return nullptr;
    }

    value_t *options = nullptr;
    if (!ski_fs::get_options_arg(args, 1, options, "std.fs.watch"))
        return nullptr;
    if (!ski_fs::validate_options(
            options, "std.fs.watch", {"recursive", "filter", "timeout_ms"}))
        return nullptr;

    bool recursive = false;
    long long timeout_ms = 5000;
    std::string filter;
    if (!ski_fs::option_bool(options, "recursive", false, recursive,
                               "std.fs.watch") ||
        !ski_fs::option_int(options, "timeout_ms", 5000, timeout_ms,
                              "std.fs.watch"))
        return nullptr;
    if (timeout_ms < 0) {
        ski_fs::raise_error("fs.invalid_option",
                              "option timeout_ms must be non-negative");
        return nullptr;
    }
    if (options) {
        value_t *filter_value = ski_fs::dict_get(options, "filter");
        if (filter_value && filter_value->type != T_null) {
            if (filter_value->type != T_string) {
                ski_fs::raise_error("fs.invalid_option",
                                      "option filter must be a string or null");
                return nullptr;
            }
            filter = ((string_value_t *)filter_value)->value;
        }
    }

    const fs::path input = ski::path_from_utf8(thread_resolve_path(path_text));
    std::error_code ec;
    if (!fs::exists(input, ec) || ec) {
        ski_fs::raise_error("fs.not_found", "watch path does not exist");
        return nullptr;
    }
    const bool is_dir = fs::is_directory(input, ec);
    if (ec) {
        ski_fs::report_error(ec, "cannot inspect watch path");
        return nullptr;
    }
    if (recursive && !is_dir) {
        ski_fs::raise_error("fs.invalid_option",
                              "recursive watch requires a directory");
        return nullptr;
    }
    fs::path target = fs::absolute(input, ec);
    if (ec) {
        ski_fs::report_error(ec, "cannot resolve watch path");
        return nullptr;
    }
    target = target.lexically_normal();
    fs::path watch_root = is_dir ? target : target.parent_path();
    if (watch_root.empty()) {
        ski_fs::raise_error("fs.invalid_path", "watch path has no parent");
        return nullptr;
    }
    const std::string file_name = is_dir ? std::string()
                                         : ski::path_to_utf8(target.filename());

    auto state = std::make_shared<watcher_state>(
        target, watch_root, !is_dir, file_name, recursive, filter, timeout_ms);
    std::string error;
    const char *kind = nullptr;
    if (!state->start(error, kind)) {
        ski_fs::raise_error(kind ? kind : "fs.watch_error",
                              error.empty() ? "cannot start file watch"
                                            : error);
        return nullptr;
    }
    return newuserdataval(&kFsWatcherType, std::static_pointer_cast<void>(state));
}

} // namespace

value_t *call_fs_watch_entry(int functype,
                             const std::vector<value_t *> &args) {
    return call_fs_watch(functype, args);
}

} // namespace ski_fs_watch

value_t *call_fs_watch_builtin(int functype,
                               const std::vector<value_t *> &args) {
    return ski_fs_watch::call_fs_watch_entry(functype, args);
}
