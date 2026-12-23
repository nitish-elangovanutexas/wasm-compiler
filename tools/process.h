// Runs an executable with its output captured to files and a time limit.
#pragma once

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>

namespace wc {

// Returns the exit status, or 128 + the signal number if it was killed.
inline int runProcess(const std::string &program, const std::string &stdoutPath,
                      const std::string &stderrPath, unsigned seconds) {
  const char *path = program.c_str();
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
    char *const argv[] = {const_cast<char *>(path), nullptr};
    execv(path, argv);
    _exit(127);
  }
  int status = 0;
  if (waitpid(child, &status, 0) != child)
    return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

} // namespace wc
