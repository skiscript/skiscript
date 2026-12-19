#ifndef SKI_PLATFORM_H
#define SKI_PLATFORM_H

/* Whether libuv's UV_TCP_REUSEPORT bind flag is available.  reuse_port needs
 * a kernel that load-balances SO_REUSEPORT listeners (Linux, FreeBSD 12+):
 * the CMake build probes uv.h there and defines this; every other platform
 * falls back to the dispatch strategy (thread/process pool distribution).
 * The OS fallback below only applies to builds that bypass CMake. */
#ifndef SKI_HAS_REUSE_PORT
#if defined(__linux__) || defined(__FreeBSD__)
#define SKI_HAS_REUSE_PORT 1
#else
#define SKI_HAS_REUSE_PORT 0
#endif
#endif

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
/* Strict UTF-8 <-> UTF-16 conversion used at Windows wide-API boundaries. */
bool platform_utf8_to_wide(const std::string &text, std::wstring &wide);
bool platform_wide_to_utf8(const std::wstring &wide, std::string &text);
#endif

/* One-time process/platform initialization: console encoding and I/O mode. */
void platform_init();

/* Return process arguments as UTF-8 strings.  On Windows this uses the wide
 * command line instead of the narrow argv, which is encoded in the active
 * ANSI code page. */
std::vector<std::string> platform_command_line_args(int argc, char **argv);

/* Absolute path of the running interpreter, or an empty string. */
std::string platform_executable_path();

/* Read an environment variable as UTF-8.  Returns false when it is unset. */
bool platform_get_env(const std::string &name, std::string &value);

/* Mutate the current process environment. */
bool platform_set_env(const std::string &name, const std::string &value);
bool platform_unset_env(const std::string &name);

/* Snapshot the current environment as UTF-8 name/value pairs. */
bool platform_environ(
    std::vector<std::pair<std::string, std::string>> &entries);

/* True when stdin / stdout is an interactive terminal. */
bool platform_stdin_is_tty();
bool platform_stdout_is_tty();

/* Terminal width in columns, or 80 when it cannot be determined. */
int platform_terminal_width();

/* Install the Ctrl-C handler used by the REPL. */
void platform_install_interrupt_handler();

/*
 * Run a shell command and capture its standard output.  Trailing line
 * endings are removed.  `env` entries are applied over the inherited
 * environment for the duration of the command.  Returns false if the command
 * could not be started.  `status` receives the exit status when available
 * (-1 otherwise).
 */
bool platform_run_command(
    const std::string &command,
    const std::vector<std::pair<std::string, std::string>> &env,
    std::string &output, int &status);

/*
 * Run a shell command with inherited standard streams and return its exit
 * status.  Returns false if the command processor could not be started.
 */
bool platform_run_command_status(
    const std::string &command,
    const std::vector<std::pair<std::string, std::string>> &env,
    int &status);

/* Read an entire file as bytes.  On failure, `error` describes the problem. */
bool platform_read_file(const std::string &path, std::string &data,
                        std::string &error);

/* Open a file using the platform's UTF-8 path handling. */
FILE *platform_open_file(const std::string &path, const char *mode);

/* Write or append `data` to a file.  On failure, `error` is set. */
bool platform_write_file(const std::string &path, const std::string &data,
                         bool append, std::string &error);

/* Return true when `path` exists. */
bool platform_file_exists(const std::string &path);

/* Opaque streaming file handle. */
struct platform_file;
using platform_file_ptr = std::shared_ptr<platform_file>;

platform_file_ptr platform_file_open(const std::string &path,
                                     const std::string &mode,
                                     std::string &error);
bool platform_file_read(const platform_file_ptr &file, size_t limit,
                        std::string &data, std::string &error);
bool platform_file_write(const platform_file_ptr &file,
                         const std::string &data, std::string &error);
bool platform_file_seek(const platform_file_ptr &file, long long offset,
                        int whence, std::string &error);
long long platform_file_tell(const platform_file_ptr &file,
                             std::string &error);
bool platform_file_eof(const platform_file_ptr &file);
bool platform_file_flush(const platform_file_ptr &file, std::string &error);
void platform_file_close(const platform_file_ptr &file, std::string &error);
bool platform_file_is_open(const platform_file_ptr &file);
std::string platform_file_path(const platform_file_ptr &file);
int platform_file_fd(const platform_file_ptr &file);

#endif
