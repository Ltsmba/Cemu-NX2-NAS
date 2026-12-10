#include <atomic>
#include <chrono>
#include <thread>

#include "SwitchTsnx.h"
#include "Cemu/Logging/CemuLogging.h"
#include "tsnx.h"
#include "tsnx_app.h"
#include "tsnx_ssl.h"
#include "tsnx_interpose.h"
#include <switch.h>
#include "runtime.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <cerrno>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
// The engine's panic hook. tsnx.h: "Must be provided by the embedding program
// on no_std targets. Called with a (non NUL-terminated) panic message; must not
// return." The release profile is panic = "abort", and Cemu does not unwind
// across the C ABI, so abort is the honest ending -- but log first, so a Rust
// panic shows up in log.txt instead of vanishing.
extern "C" void tsnx_platform_panic(const uint8_t* msg, size_t len)
{
	cemuLog_log(LogType::Force, "Tailscale: engine panic ({} bytes)", len);
	cemuLog_log(LogType::Force, "{}",
		std::string_view(reinterpret_cast<const char*>(msg), len));
	std::abort();
}
// The engine's randomness source. tsnx_app.h: "Fills buf with
// cryptographically secure random bytes (platform-provided)." It seeds the
// engine's CSPRNG and generates the machine/node/disco keys, so this must be
// a real CSPRNG -- randomGet is libnx's. Upstream's own Switch app does the
// same one-liner (switch/app/source/main.c:39).
extern "C" void tsnx_platform_random(uint8_t* buf, size_t len)
{
	randomGet(buf, len);
}
namespace SwitchTsnx
{
namespace
{
	std::unique_ptr<tsnx::Runtime> s_runtime;
	// The engine's private keys live here. They MUST persist: without them Cemu
	// is a new node on every launch and the tailnet fills with ghosts.
	// The engine writes its private keys here. tsnx_state_load_or_create()
	// never mkdirs -- upstream puts its state in a directory that already
	// exists -- so create it, tolerating EEXIST (this runs every launch).
	constexpr const char* kStateDir = "/switch/cemu/tailscale";
	constexpr const char* kStatePath = "/switch/cemu/tailscale/state";
	constexpr const char* kControlUrl = "https://controlplane.tailscale.com";

	// Read one key from launcher.ini. main_switch.cpp has an identical static
	// helper but it is file-local, and Start() runs before the handoff is parsed.
	// The spaces around '=' matter: launcher.ini is written as
	// "Wrapper/TailscaleEnabled = true".
	std::string ReadIniValue(const char* key)
	{
		FILE* file = std::fopen("sdmc:/switch/cemu/launcher.ini", "r");
		if (!file) return {};
		char line[2048]{};
		std::string result;
		const size_t keyLength = std::strlen(key);
		while (std::fgets(line, sizeof(line), file))
		{
			size_t length = std::strlen(line);
			while (length && (line[length - 1] == '\r' || line[length - 1] == '\n'))
				line[--length] = '\0';
			char* cursor = line;
			while (*cursor == ' ' || *cursor == '\t') ++cursor;
			if (std::strncmp(cursor, key, keyLength) != 0) continue;
			cursor += keyLength;
			while (*cursor == ' ' || *cursor == '\t') ++cursor;
			if (*cursor != '=') continue;
			++cursor;
			while (*cursor == ' ' || *cursor == '\t') ++cursor;
			result = cursor;
			break;
		}
		std::fclose(file);
		return result;
	}
	// Set when the engine is assigned a tailnet address. OnEvent runs on the
	// engine's own thread, so this is cross-thread by construction.
	std::atomic_bool s_hasAddress{false};

	// Engine events. text is valid only during the callback.
	void OnEvent(const TsnxEvent& ev)
	{
		switch (ev.kind)
		{
		case TSNX_EVENT_ADDRESSES:
			// The moment the tailnet is reachable. Mounting before this fails with
			// EINVAL: there is no self address to source a connect from.
			s_hasAddress.store(true, std::memory_order_release);
			break;
		case TSNX_EVENT_ERROR:
			cemuLog_log(LogType::Force, "Tailscale: error {}", ev.text ? ev.text : "");
			break;
		default:
			break;
		}
	}
}
bool Start(const std::string& auth_key)
{
	// Ask the LAYER, not s_runtime. Attach() takes the unique_ptr, so s_runtime
	// is null from the moment the engine is up, and testing it would let a
	// second call start a second engine.
	if (tsnx_interpose_active())
		return true;

	// The driver does TLS through the console's ssl service, and the
	// service checks certificate dates by the console's clock -- so only
	// trust the dates when the clock is plausible. Upstream does the same
	// (switch/app/source/main.c:246). Without this the control connection
	// never completes: "couldn't reach the control server".
	bool corrected = false;
	const uint64_t sane = tsnx_sane_unix_time(
		static_cast<uint64_t>(std::time(nullptr)), kControlUrl, &corrected);
	const bool clock_right = sane != 0 && !corrected;
	if (!clock_right)
		cemuLog_log(LogType::Force,
			"Tailscale: console clock implausible; TLS dates unchecked");
	const uint32_t ssl_rc = tsnx_ssl_init(clock_right ? 1 : 0);
	if (ssl_rc != 0)
		cemuLog_log(LogType::Force,
			"Tailscale: ssl service failed ({:08x})", ssl_rc);

	tsnx::RuntimeConfig cfg;
	cfg.control_url = kControlUrl;
	cfg.auth_key = auth_key;
	cfg.hostname = "cemu-nx2";
	cfg.state_path = kStatePath;
	cfg.udp_port = 0;  // any free port; failure means DERP only, which is fine
	cfg.on_event = OnEvent;
	std::string error;
	if (mkdir(kStateDir, 0777) != 0 && errno != EEXIST)
		cemuLog_log(LogType::Force, "Tailscale: cannot create {} (errno {})",
			kStateDir, errno);

	s_runtime = tsnx::Runtime::Start(cfg, &error);
	if (!s_runtime)
	{
		cemuLog_log(LogType::Force, "Tailscale: engine failed to start ({})", error);
		return false;
	}

	// Raise the overlay socket-buffer budget before Attach() takes the runtime.
	// The window is min(budget/10, TCP_RX), so at the 320 KB default a connection
	// gets 32 KB -- about 400 KB/s at an 80 ms round trip. Wrapper/TailscaleBufferKB
	// in launcher.ini overrides the default.
	{
		const int budgetKb = atoi(ReadIniValue("Wrapper/TailscaleBufferKB").c_str());
		const size_t budget =
			(budgetKb > 0 ? static_cast<size_t>(budgetKb) : 640) * 1024;
		s_runtime->With([&](TsnxEngine *engine) { tsnx_net_set_budget(engine, budget); });
	}

	// Hand the runtime to the socket virtualization layer, so libsmb2's sockets
	// can reach a tailnet address. Without this the layer is linked but inert:
	// Layer() returns null and every call falls through to libnx. Attach() TAKES
	// the pointer, so from here the layer owns the runtime.
	tsnx_interpose_attach(std::move(s_runtime));
	return true;
}
void Stop()
{
	// A stale true would let the next Start() mount immediately against an
	// engine that has not been given an address yet.
	s_hasAddress.store(false, std::memory_order_release);
	if (!tsnx_interpose_active())
		return;
	// Detach first: the layer owns the runtime, and detaching releases it, so
	// no thread outlives this point.
	tsnx_interpose_detach();
	// Release the ssl service with the engine that used it.
	tsnx_ssl_exit();
}
bool IsRunning()
{
	return tsnx_interpose_active();
}

bool WaitForAddress(int timeoutMs)
{
	for (int waited = 0; waited < timeoutMs; waited += 25)
	{
		if (s_hasAddress.load(std::memory_order_acquire))
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	return s_hasAddress.load(std::memory_order_acquire);
}
}  // namespace SwitchTsnx
