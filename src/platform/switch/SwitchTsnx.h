#pragma once

#include <string>

// Tailscale engine (tailscale-nx) integration: runs the engine on its own
// thread, joined to the tailnet, so SMB shares on tailnet addresses can be
// reached.
//
// The engine and driver are not thread-safe; runtime.cpp serialises them behind
// one mutex and spawns the engine thread itself, so callers only ever touch
// Start()/Stop()/IsRunning()/WaitForAddress().
namespace SwitchTsnx
{
	// Starts the engine on its own thread. `auth_key` may be empty (the saved
	// login state is used). Returns true when the engine came up; a failure is
	// logged. Safe to call twice.
	bool Start(const std::string& auth_key);

	// Stops the engine thread and frees the engine. Safe when not running.
	void Stop();

	// True while the engine thread is running.
	bool IsRunning();

	// Blocks until the engine has been assigned a tailnet address, or timeoutMs
	// elapses. Returns whether the address arrived.
	//
	// Start() returns as soon as the engine thread is up, which is NOT the same
	// as being reachable: a connect issued before the address arrives has no
	// self address to source from and fails with EINVAL. Bounded, so an
	// unreachable tailnet still lets the mount proceed and fail with a real
	// reason rather than hanging.
	bool WaitForAddress(int timeoutMs);
}
