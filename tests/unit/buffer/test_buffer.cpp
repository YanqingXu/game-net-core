// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include "gamenet/core/net/Buffer.h"
#include "gamenet/core/net/SocketsOps.h"

#include "support/StreamRead.h"
#include "support/TestAssert.h"
#include <cerrno>
#include <string>

#ifdef _WIN32
#include <array>
#else
#include <unistd.h>
#endif

namespace {

struct TestPipe {
    gamenet::net::SocketFd readFd{gamenet::net::kInvalidSocket};
    gamenet::net::SocketFd writeFd{gamenet::net::kInvalidSocket};

    TestPipe() {
#ifdef _WIN32
        gamenet::net::SocketFd fds[2]{
            gamenet::net::kInvalidSocket,
            gamenet::net::kInvalidSocket,
        };
        gamenet::net::sockets::createSocketPairOrDie(fds);
        readFd = fds[0];
        writeFd = fds[1];
#else
        int fds[2];
        GAMENET_TEST_ASSERT(::pipe(fds) == 0);
        readFd = fds[0];
        writeFd = fds[1];
#endif
    }

    ~TestPipe() {
        gamenet::net::sockets::close(readFd);
        gamenet::net::sockets::close(writeFd);
    }
};

}  // namespace

int main() {
    {
        gamenet::net::Buffer buffer;
        buffer.append("hello", 5);
        GAMENET_TEST_ASSERT(buffer.readableBytes() == 5);
        GAMENET_TEST_ASSERT(buffer.retrieveAsString(2) == "he");
        GAMENET_TEST_ASSERT(buffer.readableBytes() == 3);
        GAMENET_TEST_ASSERT(buffer.retrieveAllAsString() == "llo");
        GAMENET_TEST_ASSERT(buffer.readableBytes() == 0);
    }

    {
        TestPipe pipe;
        const std::string payload(gamenet::net::Buffer::kInitialSize + 512, 'x');
        const ssize_t written = gamenet::net::sockets::write(pipe.writeFd, payload.data(), payload.size());
        GAMENET_TEST_ASSERT(written == static_cast<ssize_t>(payload.size()));

        gamenet::net::Buffer buffer;
        gamenet::test::readTestBytes(payload.size(), [&](int& error) {
            const auto before = buffer.readableBytes();
            const auto n = buffer.readFd(pipe.readFd, &error);
            const auto appended = n > 0 ? static_cast<std::size_t>(n) : 0;
            GAMENET_TEST_ASSERT(buffer.readableBytes() == before + appended);
            return n;
        });
        GAMENET_TEST_ASSERT(buffer.readableBytes() == payload.size());
        GAMENET_TEST_ASSERT(buffer.retrieveAllAsString() == payload);
    }

    {
        TestPipe pipe;
        gamenet::net::Buffer buffer;
        const std::string payload = "write through buffer";
        buffer.append(payload);

        int savedErrno = 0;
        const ssize_t n = buffer.writeFd(pipe.writeFd, &savedErrno);
        GAMENET_TEST_ASSERT(n == static_cast<ssize_t>(payload.size()));

        gamenet::test::expectTestPayload(pipe.readFd, payload);
    }

    {
        gamenet::net::Buffer buffer;
        int savedErrno = 0;
        GAMENET_TEST_ASSERT(buffer.writeFd(gamenet::net::kInvalidSocket, &savedErrno) == -1);
        GAMENET_TEST_ASSERT(savedErrno != 0);
    }

    return 0;
}
