#include "preen/process.hpp"

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace preen {
namespace {

std::string error_message(int error) {
    return std::error_code(error, std::generic_category()).message();
}

}  // namespace

CommandOutput run_process(std::span<const std::string> arguments, bool interactive,
                          std::span<const std::string> environment) {
    if (arguments.empty()) {
        return {-1, "missing command"};
    }
    if (interactive && terminal_launcher) {
        return terminal_launcher(arguments, environment);
    }
    std::vector<char*> argv;
    for (const auto& argument : arguments) {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);

    std::vector<char*> envp;
    for (const auto& entry : environment) {
        envp.push_back(const_cast<char*>(entry.c_str()));
    }
    if (environment.empty()) {
        for (char** entry = environ; *entry != nullptr; ++entry) {
            envp.push_back(*entry);
        }
    }
    envp.push_back(nullptr);

    posix_spawnattr_t attributes;
    int error = posix_spawnattr_init(&attributes);
    if (error != 0) {
        return {-1, error_message(error)};
    }
    if (interactive) {
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGQUIT);
        error = posix_spawnattr_setsigdefault(&attributes, &signals);
        if (error == 0) {
            error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGDEF);
        }
    }

    pid_t child = -1;
    int output_pipe[2] = {-1, -1};
    if (error == 0 && interactive) {
        error = posix_spawn(&child, argv.front(), nullptr, &attributes, argv.data(), envp.data());
    } else if (error == 0 && pipe2(output_pipe, O_CLOEXEC) == -1) {
        error = errno;
    } else if (error == 0) {
        posix_spawn_file_actions_t actions;
        error = posix_spawn_file_actions_init(&actions);
        if (error == 0) {
            error = posix_spawn_file_actions_adddup2(&actions, output_pipe[1], STDOUT_FILENO);
            if (error == 0) {
                error = posix_spawn_file_actions_adddup2(&actions, output_pipe[1], STDERR_FILENO);
            }
            if (error == 0) {
                error = posix_spawn(&child, argv.front(), &actions, &attributes, argv.data(),
                                    envp.data());
            }
            posix_spawn_file_actions_destroy(&actions);
        }
        close(output_pipe[1]);
    }
    posix_spawnattr_destroy(&attributes);

    std::string output;
    if (output_pipe[0] != -1) {
        char buffer[4096];
        while (error == 0) {
            const ssize_t count = read(output_pipe[0], buffer, sizeof buffer);
            if (count > 0) {
                output.append(buffer, static_cast<std::size_t>(count));
            } else if (count == 0) {
                break;
            } else if (errno != EINTR) {
                error = errno;
            }
        }
        close(output_pipe[0]);
    }

    if (child != -1) {
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited == -1 && errno == EINTR);
        if (error == 0 && waited == -1) {
            error = errno;
        }
        if (error == 0) {
            if (WIFEXITED(status)) {
                return {WEXITSTATUS(status), std::move(output)};
            }
            if (WIFSIGNALED(status)) {
                return {128 + WTERMSIG(status), std::move(output)};
            }
        }
    }
    return {-1, error_message(error)};
}

}  // namespace preen
