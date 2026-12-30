#include "runtime.hpp"
#include "io.hpp"
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace eaidk {
namespace {
using namespace std::chrono_literals;
struct Pipe {
    int ends[2]{-1,-1};
    Fd reader, writer;
    Pipe() : reader(pipe2(ends, O_CLOEXEC) ? -1 : ends[0]), writer(ends[1]) {
        if (reader.get() <= 2 || fcntl(reader.get(), F_SETFL, O_NONBLOCK))
            throw std::runtime_error("pipe setup");
    }
};
struct Child {
    pid_t pid;
    ~Child() {
        if (pid <= 0) return;
        // Keep the leader unreaped until after killing the group to avoid PID reuse.
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        auto end = Clock::now()+1s;
        do {
            auto rc = waitpid(pid, nullptr, WNOHANG);
            if (rc == pid || (rc < 0 && errno == ECHILD)) return;
            poll(nullptr, 0, 5);
        } while (Clock::now() < end);
    }
};
}

Result run(const std::vector<std::string> &args, std::chrono::milliseconds timeout, size_t limit) {
    if (args.empty() || !args[0].starts_with('/') || args.size() > 256 || timeout <= 0ms || timeout > 1h || limit > 64*1024*1024)
        throw std::invalid_argument("invalid process specification");
    std::vector<char *> av;
    for (const auto &s : args) {
        if (s.contains('\0') || s.size() > 65535) throw std::invalid_argument("invalid argument");
        av.push_back(const_cast<char *>(s.c_str()));
    }
    av.push_back(nullptr);
    Result result;
    if (interrupted()) { result.reason = Stop::cancelled; return result; }
    auto deadline = Clock::now() + timeout;
    Pipe output, error;
    Fd input(open("/dev/null", O_RDONLY|O_CLOEXEC));
    auto pid = fork();
    if (pid < 0) throw std::system_error(errno, std::generic_category(), "fork");
    if (!pid) {
        if (setpgid(0, 0) || dup2(input.get(), 0) < 0 || dup2(output.writer.get(), 1) < 0 ||
            dup2(error.writer.get(), 2) < 0 || close_range(3, ~0u, 0)) _exit(126);
        char path[] = "PATH=/usr/sbin:/usr/bin:/sbin:/bin", locale[] = "LC_ALL=C";
        char *env[] = {path, locale, nullptr};
        execve(av[0], av.data(), env);
        _exit(errno == ENOENT ? 127 : 126);
    }
    Child child{pid};
    std::array<pollfd,2> pipes{{{output.reader.get(), POLLIN, 0}, {error.reader.get(), POLLIN, 0}}};
    // Parent writers are closed here so EOF includes all descendant writers.
    { auto a = std::move(output.writer); auto b = std::move(error.writer); }
    for (;;) {
        if (interrupted()) { result.reason = Stop::cancelled; return result; }
        if (Clock::now() >= deadline) { result.reason = Stop::timeout; return result; }
        if (pipes[0].fd < 0 && pipes[1].fd < 0) {
            int status = 0;
            auto rc = waitpid(pid, &status, WNOHANG);
            if (rc < 0 && errno == EINTR) continue;
            if (rc < 0) { child.pid = -1; throw std::runtime_error("waitpid failed"); }
            if (rc == pid) {
                child.pid = -1;
                if (WIFSIGNALED(status)) { result.reason = Stop::signal; result.code = 128 + WTERMSIG(status); }
                else result.code = WEXITSTATUS(status);
                return result;
            }
            poll(nullptr, 0, 1);
            continue;
        }
        if (poll(pipes.data(), pipes.size(), 10) < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error("poll failed");
        }
        for (auto &p : pipes) {
            if (!p.revents) continue;
            char buffer[8192];
            auto n = read(p.fd, buffer, sizeof buffer);
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            if (n < 0) throw std::runtime_error("pipe read failed");
            if (!n) { p.fd = -1; continue; }
            auto len = static_cast<size_t>(n);
            if (len > limit) { result.reason = Stop::overflow; return result; }
            limit -= len;
            (p.fd == output.reader.get() ? result.out : result.err).append(buffer, len);
        }
    }
}
}
