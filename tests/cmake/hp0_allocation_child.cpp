// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include <pthread.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <string_view>

namespace {

// Keep the explicit calls observable even in optimized builds.
thread_local void* volatile pointer;

void exercise(std::string_view mode) {
    if (mode == "control") return;
    if (mode == "failure") {
        volatile std::size_t impossible = std::numeric_limits<std::size_t>::max();
        pointer = ::operator new(impossible, std::nothrow);
        if (pointer) std::abort();
        return;
    }

    constexpr auto alignment = std::align_val_t{64};
    pointer = ::operator new(64);
    ::operator delete(pointer);
    pointer = ::operator new[](64);
    ::operator delete[](pointer);
    pointer = ::operator new(64, std::nothrow);
    ::operator delete(pointer);
    pointer = ::operator new[](64, std::nothrow);
    ::operator delete[](pointer);
    pointer = ::operator new(64, alignment);
    ::operator delete(pointer, alignment);
    pointer = ::operator new[](64, alignment);
    ::operator delete[](pointer, alignment);
    pointer = ::operator new(64, alignment, std::nothrow);
    ::operator delete(pointer, alignment);
    pointer = ::operator new[](64, alignment, std::nothrow);
    ::operator delete[](pointer, alignment);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view mode(argv[1]);
    if (mode != "control" && mode != "allocate" && mode != "failure") return 2;
    pthread_t worker;
    auto run = [](void* argument) -> void* {
        exercise(static_cast<char*>(argument));
        return nullptr;
    };
    if (::pthread_create(&worker, nullptr, run, argv[1]) != 0) return 1;
    exercise(mode);
    if (::pthread_join(worker, nullptr) != 0) return 1;
    std::puts("ok");
}
