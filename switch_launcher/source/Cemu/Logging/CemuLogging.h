#pragma once
// Launcher stand-in for Cemu's logger.
//
// The launcher compiles the core's SwitchStorage.cpp unchanged (copied to
// launcher/src/platform/switch/common), so both programs share one SMB layer:
// parallel connections, block cache, handle reuse. That file includes
// "Cemu/Logging/CemuLogging.h" and calls cemuLog_log(LogType::Force, ...).
// The launcher has no log file, so this header accepts those calls and
// discards them.
//
// SWITCHSTORAGE_IN_LAUNCHER selects the launcher's defaults in SwitchStorage.cpp
// (one connection, a small block cache, no startup cache on the SD card).
#define SWITCHSTORAGE_IN_LAUNCHER 1

#include <string_view>

enum class LogType
{
	Force
};

template <typename... Args>
inline void cemuLog_log(LogType, std::string_view, const Args&...)
{
}
