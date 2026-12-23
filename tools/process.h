// Child processes: one-off runs with output captured to files, and a long-lived
// helper spoken to over pipes.
#pragma once

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace wc {

inline std::vector<char *> argumentPointers(
    const std::vector<std::string> &arguments) {
  std::vector<char *> pointers;
  for (const std::string &a : arguments)
    pointers.push_back(const_cast<char *>(a.c_str()));
  pointers.push_back(nullptr);
  return pointers;
}

// Runs a program, found on PATH. Returns the exit status, or 128 + the signal
// number if it was killed.
inline int runProcess(const std::vector<std::string> &arguments,
                      const std::string &stdoutPath,
                      const std::string &stderrPath, unsigned seconds) {
  std::vector<char *> argv = argumentPointers(arguments);
  const char *out = stdoutPath.c_str();
  const char *err = stderrPath.c_str();
  pid_t child = fork();
  if (child < 0)
    return -1;
  if (child == 0) {
    // Only async-signal-safe calls until exec.
    int o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int e = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (o < 0 || e < 0 || dup2(o, 1) < 0 || dup2(e, 2) < 0)
      _exit(126);
    alarm(seconds); // Survives exec.
    execvp(argv[0], argv.data());
    _exit(127);
  }
  int status = 0;
  if (waitpid(child, &status, 0) != child)
    return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

// A child that answers requests on its standard output.
class Helper {
public:
  explicit Helper(std::vector<std::string> arguments)
      : arguments_(std::move(arguments)) {}
  Helper(const Helper &) = delete;
  Helper &operator=(const Helper &) = delete;
  ~Helper() { stop(); }

  // Sends one line, starting the child if it is not running.
  bool send(const std::string &line) {
    if (pid_ < 0 && !start())
      return false;
    std::string text = line + "\n";
    return ::write(to_, text.data(), text.size()) ==
           static_cast<ssize_t>(text.size());
  }

  // Reads exactly `n` bytes, or up to a newline if `n` is zero (the newline is
  // dropped). False on end of file or after `milliseconds` without data.
  bool receive(std::string &out, std::size_t n, int milliseconds) {
    out.clear();
    for (;;) {
      std::size_t found = n ? n : buffer_.find('\n');
      if (n ? buffer_.size() >= n : found != std::string::npos) {
        out = buffer_.substr(0, found);
        buffer_.erase(0, found + (n ? 0 : 1));
        return true;
      }
      pollfd ready{from_, POLLIN, 0};
      if (poll(&ready, 1, milliseconds) <= 0)
        return false;
      char chunk[4096];
      ssize_t got = read(from_, chunk, sizeof chunk);
      if (got <= 0)
        return false;
      buffer_.append(chunk, static_cast<std::size_t>(got));
    }
  }

  // Kills the child; the next send starts a new one.
  void stop() {
    if (pid_ < 0)
      return;
    close(to_);
    close(from_);
    kill(pid_, SIGKILL);
    waitpid(pid_, nullptr, 0);
    pid_ = -1;
    buffer_.clear();
  }

private:
  bool start() {
    std::vector<char *> argv = argumentPointers(arguments_);
    int in[2], out[2];
    // Close-on-exec, so that one helper does not hold another's pipes open.
    if (pipe2(in, O_CLOEXEC) != 0)
      return false;
    if (pipe2(out, O_CLOEXEC) != 0) {
      close(in[0]);
      close(in[1]);
      return false;
    }
    pid_ = fork();
    if (pid_ == 0) {
      if (dup2(in[0], 0) < 0 || dup2(out[1], 1) < 0)
        _exit(126);
      execvp(argv[0], argv.data());
      _exit(127);
    }
    close(in[0]);
    close(out[1]);
    to_ = in[1];
    from_ = out[0];
    return pid_ > 0;
  }

  std::vector<std::string> arguments_;
  std::string buffer_;
  pid_t pid_ = -1;
  int to_ = -1, from_ = -1;
};

} // namespace wc
