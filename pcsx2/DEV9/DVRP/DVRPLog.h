// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "fmt/format.h"

// DVRP_STANDALONE: built without PCSX2 (devtools/dvrp/run).
#ifdef DVRP_STANDALONE
#include <cstdio>
#define DVRP_LOG(...) std::fprintf(stderr, "%s\n", fmt::format(__VA_ARGS__).c_str())
#define DVRP_DEVLOG DVRP_LOG
#else
#include "common/Console.h"
#define DVRP_LOG(...) Console.WriteLn(Color_StrongBlue, fmt::format(__VA_ARGS__))
// Shown with verbose logging.
#define DVRP_DEVLOG(...) DevCon.WriteLn(Color_StrongBlue, fmt::format(__VA_ARGS__))
#endif
