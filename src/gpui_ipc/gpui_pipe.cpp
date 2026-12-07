// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpui_ipc/gpui_pipe.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <limits>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/poll.h>
#include <unistd.h>
#endif

namespace GpuiIpc {

struct PipeTransport::Impl {
#ifdef _WIN32
    HANDLE input{};
    HANDLE output{};

    ~Impl() {
        if (output) {
            CloseHandle(output);
        }
    }

    bool Open() {
        input = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
        const HANDLE stderr_handle = GetStdHandle(STD_ERROR_HANDLE);
        const HANDLE process = GetCurrentProcess();
        if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(stdout_handle) != FILE_TYPE_PIPE ||
            !DuplicateHandle(process, stdout_handle, process, &output, 0, FALSE,
                             DUPLICATE_SAME_ACCESS)) {
            return false;
        }
        // Keep the saved pipe exclusive to protocol messages, including for Win32 writers.
        return SetStdHandle(STD_OUTPUT_HANDLE, stderr_handle) &&
               _dup2(_fileno(stderr), _fileno(stdout)) == 0;
    }

    bool Read(std::array<char, MaxLine>& buffer, std::size_t& size) const {
        size = 0;
        DWORD available{};
        if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
            return false;
        }
        if (available == 0) {
            return true;
        }
        DWORD received{};
        if (!ReadFile(input, buffer.data(), std::min(available, static_cast<DWORD>(buffer.size())),
                      &received, nullptr)) {
            return false;
        }
        size = received;
        return received != 0;
    }

    bool Write(std::string_view message) const {
        while (!message.empty()) {
            const DWORD chunk = static_cast<DWORD>(
                (std::min<std::size_t>)(message.size(), (std::numeric_limits<DWORD>::max)()));
            DWORD written{};
            if (!WriteFile(output, message.data(), chunk, &written, nullptr) || written == 0) {
                return false;
            }
            message.remove_prefix(written);
        }
        return true;
    }
#else
    int output{-1};

    ~Impl() {
        if (output >= 0) {
            close(output);
        }
    }

    bool Open() {
        if (isatty(STDIN_FILENO) || isatty(STDOUT_FILENO)) {
            return false;
        }
        output = dup(STDOUT_FILENO);
        if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
            return false;
        }
        // A vanished parent must trigger orderly shutdown instead of SIGPIPE termination.
        return signal(SIGPIPE, SIG_IGN) != SIG_ERR;
    }

    bool Read(std::array<char, MaxLine>& buffer, std::size_t& size) const {
        size = 0;
        pollfd pfd{STDIN_FILENO, POLLIN, 0};
        const int ready = poll(&pfd, 1, 0);
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            return true;
        }
        if (ready < 0 || !(pfd.revents & (POLLIN | POLLHUP))) {
            return false;
        }
        const auto received = read(STDIN_FILENO, buffer.data(), buffer.size());
        if (received < 0 && errno == EINTR) {
            return true;
        }
        if (received <= 0) {
            return false;
        }
        size = static_cast<std::size_t>(received);
        return true;
    }

    bool Write(std::string_view message) const {
        while (!message.empty()) {
            const auto written = write(output, message.data(), message.size());
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                return false;
            }
            message.remove_prefix(static_cast<std::size_t>(written));
        }
        return true;
    }
#endif
};

PipeTransport::PipeTransport() = default;
PipeTransport::~PipeTransport() = default;

bool PipeTransport::Open() {
    auto impl = std::make_unique<Impl>();
    if (!impl->Open()) {
        return false;
    }
    impl_ = std::move(impl);
    pending_.clear();
    return true;
}

PollStatus PipeTransport::PollLines(const std::function<void(std::string_view)>& on_line) {
    if (!impl_) {
        return PollStatus::Closed;
    }
    for (;;) {
        std::array<char, MaxLine> chunk{};
        std::size_t received = 0;
        if (!impl_->Read(chunk, received)) {
            return PollStatus::Closed;
        }
        if (received == 0) {
            return PollStatus::Ok;
        }
        pending_.append(chunk.data(), received);
        std::size_t newline = std::string::npos;
        while ((newline = pending_.find('\n')) != std::string::npos) {
            if (newline > MaxLine) {
                pending_.clear();
                return PollStatus::FrameTooLarge;
            }
            const std::string line = pending_.substr(0, newline);
            pending_.erase(0, newline + 1);
            if (!line.empty()) {
                on_line(line);
            }
        }
        if (pending_.size() > MaxLine) {
            pending_.clear();
            return PollStatus::FrameTooLarge;
        }
    }
}

bool PipeTransport::Write(std::string_view message) const {
    return impl_ && impl_->Write(message);
}

} // namespace GpuiIpc
