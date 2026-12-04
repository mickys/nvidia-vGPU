// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <windows.h>
#include <string>
#include <vector>

// The collector is C++. The API substitutes and case runner are C.
#define wprintf display_fixture_printf
#define main display_fixture_run
#include "../../../src/um/osvgpu_active_display_paths.cpp"
