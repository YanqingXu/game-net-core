// Copyright 2026 Yanqing Xu
// SPDX-License-Identifier: Apache-2.0

#include <windows.h>
#include "support/TestAssert.h"

int main(int argc, char**) {
    GAMENET_TEST_ASSERT(argc == 1);
    ::Sleep(750000);
}
