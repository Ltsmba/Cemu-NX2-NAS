#include "SwitchStorage.h"

#include <switch.h>
#if defined(__SWITCH2__)
#include "SwitchUsbHsFsStub.h"
#else
#include <usbhsfs.h>
#endif
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include "Cemu/Logging/CemuLogging.h"

#include <sys/iosupport.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_set>
#include <mutex>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <list>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace SwitchStorage
{
namespace
{
constexpr size_t kSmbReadAheadMin = 64 * 1024;
// 4 MB, not 512 KB. Measured over a tailnet share: 408 misses in 350 s is 858 ms
// per miss, of which 27 ms is transfer at 100 Mbps -- so 831 ms is ROUND-TRIP
// LATENCY. Capping the read-ahead at 512 KB fixes the ceiling no matter how fast
// the link is: 389 KB/s against a 12.5 MB/s link, 3% utilisation. More bytes per
// round trip is the only lever that makes the latency stop mattering. The budget
// below has 16x headroom, so the cap was the binding constraint.
constexpr size_t kSmbReadAheadMax = 4 * 1024 * 1024;
// The second fill of a proven sequential stream (see the ramp in smbRead).
constexpr size_t kSmbReadAheadRampStart = 1024 * 1024;
constexpr size_t kSmbReadAheadBudget = 64 * 1024 * 1024;

// Parallel SMB connections ("lanes"). Measured over a mobile-broadband internet
// path: ONE TCP connection gets 3-8 Mbit/s however large its window, while
// FOUR separate connections together got 18-29 Mbit/s. The route limits each TCP
// connection on its own (loss), so the only lever is more connections. libsmb2's
// sync API is one socket with one request in flight, so each lane is its own
// context, on its own thread, with its own read-only file handles.
// Storage/SmbConnections in launcher.ini sets the total (1 = the old behaviour).
//
// The launcher compiles this same file with SWITCHSTORAGE_IN_LAUNCHER=1 (from
// its CemuLogging.h shim). Its indexing reads are small, so it keeps one
// connection and a small block cache by default.
#ifndef SWITCHSTORAGE_IN_LAUNCHER
#define SWITCHSTORAGE_IN_LAUNCHER 0
#endif
constexpr int kSmbMaxConnections = 8;
constexpr int kSmbDefaultConnections = SWITCHSTORAGE_IN_LAUNCHER ? 1 : 4;
// A read is split only into chunks of at least this size: below it the extra
// round trip of a lane costs more than the parallelism buys.
constexpr size_t kSmbParallelChunkMin = 256 * 1024;
std::atomic<int> s_smbConnections{kSmbDefaultConnections};

// libsmb2 links every context into one global list (lib/init.c, active_contexts)
// with no lock, so creating or destroying contexts on several threads at once
// would corrupt it. Every smb2_init_context/smb2_destroy_context goes through here.
std::mutex s_smb2ContextMutex;

smb2_context* CreateSmbContext()
{
	std::lock_guard<std::mutex> lock(s_smb2ContextMutex);
	return smb2_init_context();
}

void DestroySmbContext(smb2_context* context)
{
	if (!context)
		return;
	std::lock_guard<std::mutex> lock(s_smb2ContextMutex);
	smb2_destroy_context(context);
}

// Set by Shutdown(): the process is exiting. Closing handles and disconnecting
// politely is then skipped; destroying a context only closes its socket, and the
// server drops the session and its handles when the connection goes.
// Why: both programs stop Tailscale before Shutdown(), so for a tailnet share every
// smb2_close / smb2_disconnect_share went to a dead tunnel and waited out the 6 s
// timeout. With parked handles (up to 4) and lanes (3) that froze the launcher for
// 10-15 s after A was pressed, and slowed every exit.
std::atomic<bool> s_smbQuickShutdown{false};
bool SmbPoliteClose() { return !s_smbQuickShutdown.load(std::memory_order_acquire); }

// Shared block cache, per mount, in 64 KB blocks. Over the tailnet Cemu opened
// the same .wux four times during one launch and re-read the same ~3.3 MB header
// each time: ~17 reads per pass at ~80 ms of round trip each, 7.5 s of a 22 s
// load spent re-fetching bytes already fetched. Blocks outlive the SmbFile that
// fetched them, so a re-open reads memory. Storage/SmbBlockCacheMB (0 = off).
constexpr size_t kSmbBlockSize = 64 * 1024;
constexpr size_t kSmbDefaultBlockCacheMB = SWITCHSTORAGE_IN_LAUNCHER ? 16 : 64;
std::atomic<size_t> s_smbBlockCacheBytes{kSmbDefaultBlockCacheMB * 1024 * 1024};

struct SmbMount;
struct SmbDevice;

struct SmbFile
{
	std::shared_ptr<SmbMount>* lifetime;
	SmbMount* mount;
	smb2fh* handle;
	uint8_t* readAhead;
	size_t readAheadCapacity;
	size_t readAheadOffset;
	size_t readAheadSize;
	unsigned sequentialReads;
	uint64_t position;
	// File-space cache validity: the cached block covers [cacheStart, cacheStart+readAheadSize).
	// Replaces the old "handle is sequential" assumption that desynced on WUX far-jump reads.
	uint64_t cacheStart;
	// End-of-file size, captured at open (smb2_stat_64.smb2_size). Backs pure-arithmetic
	// seeks and the pos>=size short-circuit. 0 = unknown (treat reads as unbounded).
	uint64_t size;
	// smb2_fstat result from open time. A read-only file answers fstat from it:
	// Cemu calls fstat twice per open, ~65 ms each over the tailnet.
	struct smb2_stat_64 openInfo;
	bool haveOpenInfo;
	int flags;
	bool openedOnce;
	char path[PATH_MAX];
};

struct SmbDir
{
	std::shared_ptr<SmbMount>* lifetime;
	SmbMount* mount;
	smb2dir* handle;
	struct CachedEntry
	{
		char name[NAME_MAX]{};
		struct stat info{};
	};
	std::vector<CachedEntry>* entries;
	size_t index;
};

// One extra SMB connection to the same share, owned by its own thread. Only that
// thread touches `context` and `handles`; other threads hand it work through
// `job` (under `mutex`) and learn whether it is usable from `ready`.
struct SmbLane
{
	int index = 0;
	SmbShare config;
	smb2_context* context = nullptr;
	std::unordered_map<std::string, smb2fh*> handles;
	std::chrono::steady_clock::time_point nextConnect{};
	unsigned connectFailures = 0;
	std::atomic_bool ready{false};
	std::mutex mutex;
	std::condition_variable wake;
	std::function<void(SmbLane&)> job;
	bool stop = false;
	std::thread thread;
};

void StopLanes(std::vector<std::unique_ptr<SmbLane>>& lanes);

// LRU of 64 KB blocks keyed by (path, block index). Every access happens with
// the owning mount's ioMutex held, so it needs no lock of its own.
struct SmbBlockCache
{
	struct Block
	{
		std::string path;
		uint64_t index;
		uint64_t fileSize; // size of the file when fetched; a different size = stale
		std::vector<uint8_t> data; // kSmbBlockSize, or shorter for the last block of a file
	};
	std::list<Block> lru; // front = most recently used
	std::unordered_map<std::string, std::list<Block>::iterator> map;
	size_t bytes = 0;

	static std::string Key(const std::string& path, uint64_t index)
	{
		return path + '\n' + std::to_string(index);
	}

	const Block* Find(const std::string& path, uint64_t index, uint64_t fileSize)
	{
		const auto found = map.find(Key(path, index));
		if (found == map.end() || found->second->fileSize != fileSize)
			return nullptr;
		lru.splice(lru.begin(), lru, found->second);
		return &*found->second;
	}

	void Insert(const std::string& path, uint64_t index, uint64_t fileSize, const uint8_t* data,
	            size_t length, size_t capacity)
	{
		if (capacity == 0 || length == 0 || length > capacity)
			return;
		const std::string key = Key(path, index);
		const auto found = map.find(key);
		if (found != map.end())
		{
			bytes -= found->second->data.size();
			lru.erase(found->second);
			map.erase(found);
		}
		while (bytes + length > capacity && !lru.empty())
		{
			bytes -= lru.back().data.size();
			map.erase(Key(lru.back().path, lru.back().index));
			lru.pop_back();
		}
		lru.push_front(Block{path, index, fileSize, std::vector<uint8_t>(data, data + length)});
		map.emplace(key, lru.begin());
		bytes += length;
	}

	// Drop every block of `path` (a write, truncate, rename or unlink touched it).
	void ErasePath(const std::string& path)
	{
		for (auto it = lru.begin(); it != lru.end();)
		{
			if (it->path == path)
			{
				bytes -= it->data.size();
				map.erase(Key(it->path, it->index));
				it = lru.erase(it);
			}
			else
				++it;
		}
	}

	void Clear()
	{
		lru.clear();
		map.clear();
		bytes = 0;
	}
};

// ---- Startup cache on the SD card ---------------------------------------------
// Every launch of a game reads the same blocks of its disc image before it runs:
// measured over a mobile-broadband tailnet, about 3 s of a 6.7-10 s start went on
// round trips for them (Zelda 11 MB, Mario Kart 8 15 MB, Smash 28 MB). The first
// launch of a game records the 64 KB blocks it fetched in its first 30 s into one
// file on the SD card; later launches read those blocks from the SD card. A file
// is used only while the game file's size and modification time still match, so
// a replaced game file is never served from an old copy.
// Storage/SmbStartupCacheMB in launcher.ini caps each game's file (0 = off).
// The launcher (SWITCHSTORAGE_IN_LAUNCHER) never uses it.
//
// File layout: the blocks, 64 KB slots in the order they were recorded; then
// the block index of each slot (uint64); then the cache key; then SdFooter.
constexpr size_t kSmbDefaultStartupCacheMB = SWITCHSTORAGE_IN_LAUNCHER ? 0 : 64;
std::atomic<size_t> s_smbStartupCacheBytes{kSmbDefaultStartupCacheMB * 1024 * 1024};
constexpr auto kSdRecordWindow = std::chrono::seconds(30);
constexpr uint64_t kSdMinFileSize = 64ull * 1024 * 1024; // disc images, not small files
constexpr size_t kSdQueueMax = 16 * 1024 * 1024;         // blocks waiting to be written
constexpr size_t kSdMaxFiles = 12;                       // games kept; oldest removed
constexpr char kSdCacheDir[] = "sdmc:/switch/cemu/smbcache";
constexpr char kSdMagic[8] = {'C', 'E', 'M', 'U', 'S', 'M', 'B', '1'};

struct SdFooter
{
	char magic[8];
	uint32_t version;
	uint32_t count; // blocks stored
	uint64_t fileSize;
	uint64_t mtime;
	uint64_t mtimeNsec;
	uint32_t keyLength;
	uint32_t reserved;
};

uint64_t Fnv1a(const std::string& text)
{
	uint64_t hash = 1469598103934665603ull;
	for (const unsigned char c : text)
	{
		hash ^= c;
		hash *= 1099511628211ull;
	}
	return hash;
}

std::string SdCacheKey(const SmbShare& share, const std::string& path)
{
	return share.server + '\n' + share.share + '\n' + path;
}

std::string SdCachePath(const std::string& key, const char* suffix)
{
	char name[48];
	std::snprintf(name, sizeof(name), "/%016llx%s", static_cast<unsigned long long>(Fnv1a(key)), suffix);
	return std::string(kSdCacheDir) + name;
}

// A saved startup cache, open for reading. Guarded by the owning mount's ioMutex.
struct SdCacheEntry
{
	FILE* file = nullptr;
	std::unordered_map<uint64_t, uint32_t> slots; // block index -> slot
	~SdCacheEntry()
	{
		if (file)
			std::fclose(file);
	}
};

// The saved cache for `key`, if it was made from a file of this size and mtime.
// One that no longer matches is deleted, so this launch records a fresh one.
std::unique_ptr<SdCacheEntry> LoadSdCache(const std::string& key, const struct smb2_stat_64& info)
{
	const std::string path = SdCachePath(key, ".blk");
	FILE* file = std::fopen(path.c_str(), "rb");
	if (!file)
		return nullptr;
	auto entry = std::make_unique<SdCacheEntry>();
	entry->file = file;
	SdFooter footer{};
	const char* problem = nullptr;
	if (std::fseek(file, -static_cast<long>(sizeof(footer)), SEEK_END) != 0 ||
	    std::fread(&footer, sizeof(footer), 1, file) != 1 ||
	    std::memcmp(footer.magic, kSdMagic, sizeof(kSdMagic)) != 0 || footer.version != 1 ||
	    footer.count > (1u << 16) || footer.keyLength > 4096)
		problem = "unreadable";
	else if (footer.fileSize != info.smb2_size || footer.mtime != info.smb2_mtime ||
	         footer.mtimeNsec != info.smb2_mtime_nsec)
		problem = "out of date (the game file changed)";
	else
	{
		std::vector<uint64_t> index(footer.count);
		std::string storedKey(footer.keyLength, '\0');
		const long indexOffset = static_cast<long>(footer.count) * static_cast<long>(kSmbBlockSize);
		if (std::fseek(file, indexOffset, SEEK_SET) != 0 ||
		    (footer.count && std::fread(index.data(), sizeof(uint64_t), footer.count, file) != footer.count) ||
		    (footer.keyLength && std::fread(storedKey.data(), 1, footer.keyLength, file) != footer.keyLength))
			problem = "unreadable";
		else if (storedKey != key)
			problem = "for another file";
		else
			for (uint32_t slot = 0; slot < footer.count; ++slot)
				entry->slots.emplace(index[slot], slot);
	}
	if (problem)
	{
		entry.reset();
		std::remove(path.c_str());
		return nullptr;
	}
	return entry;
}

bool ReadSdBlock(SdCacheEntry* entry, uint32_t slot, uint8_t* destination, size_t length)
{
	const long offset = static_cast<long>(slot) * static_cast<long>(kSmbBlockSize);
	return std::fseek(entry->file, offset, SEEK_SET) == 0 &&
	       std::fread(destination, 1, length, entry->file) == length;
}

// Records one game file's first blocks. Blocks arrive from ReadRange (under a
// mount's ioMutex) and a thread of its own writes them, so the game never waits
// for the SD card. One recording per process: the game being launched.
struct SdRecorder
{
	std::mutex mutex;
	std::condition_variable wake;
	std::thread thread;
	bool active = false; // still accepting blocks
	bool stop = false;   // Shutdown: write what is queued and finish
	std::string path;
	std::string key;
	struct smb2_stat_64 info{};
	std::chrono::steady_clock::time_point started{};
	size_t budget = 0;
	size_t accepted = 0;
	std::unordered_set<uint64_t> seen;
	std::deque<std::pair<uint64_t, std::vector<uint8_t>>> queue;
	size_t queuedBytes = 0;
};
// Never destroyed: a static std::thread still joinable at exit would call
// std::terminate if the process ended without Shutdown().
SdRecorder& s_sdRecorder = *new SdRecorder;
std::atomic_bool s_sdRecorderUsed{false};
std::atomic_bool s_sdRecording{false};

// Keeps the newest kSdMaxFiles caches; removes left-over .tmp files of other runs.
void PruneSdCache(const std::string& keep)
{
	DIR* directory = opendir(kSdCacheDir);
	if (!directory)
		return;
	std::vector<std::pair<time_t, std::string>> files;
	while (const struct dirent* entry = readdir(directory))
	{
		const std::string name = entry->d_name;
		const std::string full = std::string(kSdCacheDir) + "/" + name;
		if (full == keep)
			continue;
		if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0)
			std::remove(full.c_str());
		else if (name.size() > 4 && name.compare(name.size() - 4, 4, ".blk") == 0)
		{
			struct stat info{};
			if (stat(full.c_str(), &info) == 0)
				files.emplace_back(info.st_mtime, full);
		}
	}
	closedir(directory);
	if (files.size() + 1 <= kSdMaxFiles)
		return;
	std::sort(files.begin(), files.end());
	for (size_t index = 0; index + kSdMaxFiles < files.size() + 1; ++index)
		std::remove(files[index].second.c_str());
}

void SdRecorderMain()
{
	SdRecorder& recorder = s_sdRecorder;
	std::string key;
	struct smb2_stat_64 info{};
	std::chrono::steady_clock::time_point started;
	{
		std::lock_guard<std::mutex> lock(recorder.mutex);
		key = recorder.key;
		info = recorder.info;
		started = recorder.started;
	}
	mkdir(kSdCacheDir, 0777);
	const std::string tmpPath = SdCachePath(key, ".tmp");
	const std::string finalPath = SdCachePath(key, ".blk");
	FILE* out = std::fopen(tmpPath.c_str(), "wb");
	if (!out)
		cemuLog_log(LogType::Force, "SMB startup cache: could not create {} (errno {})", tmpPath, errno);
	std::vector<uint64_t> written;
	std::vector<uint8_t> padded(kSmbBlockSize);
	bool failed = !out;
	for (;;)
	{
		std::pair<uint64_t, std::vector<uint8_t>> item;
		bool have = false;
		bool done = false;
		{
			std::unique_lock<std::mutex> lock(recorder.mutex);
			const auto deadline = started + kSdRecordWindow;
			recorder.wake.wait_until(lock, deadline, [&] {
				return !recorder.queue.empty() || recorder.stop || !recorder.active;
			});
			if (recorder.active && std::chrono::steady_clock::now() >= deadline)
				recorder.active = false;
			if (!recorder.queue.empty())
			{
				item = std::move(recorder.queue.front());
				recorder.queue.pop_front();
				recorder.queuedBytes -= item.second.size();
				have = true;
			}
			else if (!recorder.active || recorder.stop)
			{
				recorder.active = false;
				done = true;
			}
		}
		if (done)
			break;
		if (!have || failed)
			continue;
		// Every slot is a full 64 KB; the last block of a file is padded.
		const uint8_t* data = item.second.data();
		if (item.second.size() < kSmbBlockSize)
		{
			std::fill(padded.begin(), padded.end(), 0);
			std::memcpy(padded.data(), item.second.data(), item.second.size());
			data = padded.data();
		}
		if (std::fwrite(data, kSmbBlockSize, 1, out) != 1)
		{
			cemuLog_log(LogType::Force, "SMB startup cache: writing {} failed (errno {})", tmpPath, errno);
			failed = true;
			continue;
		}
		written.push_back(item.first);
	}
	s_sdRecording.store(false, std::memory_order_release);

	if (!out)
		return;
	SdFooter footer{};
	std::memcpy(footer.magic, kSdMagic, sizeof(kSdMagic));
	footer.version = 1;
	footer.count = static_cast<uint32_t>(written.size());
	footer.fileSize = info.smb2_size;
	footer.mtime = info.smb2_mtime;
	footer.mtimeNsec = info.smb2_mtime_nsec;
	footer.keyLength = static_cast<uint32_t>(key.size());
	if (!failed && !written.empty() &&
	    std::fwrite(written.data(), sizeof(uint64_t), written.size(), out) == written.size() &&
	    std::fwrite(key.data(), 1, key.size(), out) == key.size() &&
	    std::fwrite(&footer, sizeof(footer), 1, out) == 1 && std::fclose(out) == 0)
	{
		std::remove(finalPath.c_str());
		if (std::rename(tmpPath.c_str(), finalPath.c_str()) == 0)
		{
			PruneSdCache(finalPath);
			return;
		}
		cemuLog_log(LogType::Force, "SMB startup cache: could not rename {} (errno {})", tmpPath, errno);
	}
	else
	{
		std::fclose(out);
	}
	std::remove(tmpPath.c_str());
}

// Called with a mount's ioMutex held, when a large game file has no saved cache.
void StartSdRecording(const std::string& key, const std::string& path,
                      const struct smb2_stat_64& info, size_t budget)
{
	if (s_sdRecorderUsed.exchange(true))
		return;
	SdRecorder& recorder = s_sdRecorder;
	std::lock_guard<std::mutex> lock(recorder.mutex);
	recorder.key = key;
	recorder.path = path;
	recorder.info = info;
	recorder.budget = budget;
	recorder.started = std::chrono::steady_clock::now();
	recorder.active = true;
	s_sdRecording.store(true, std::memory_order_release);
	try
	{
		recorder.thread = std::thread(SdRecorderMain);
	}
	catch (...)
	{
		recorder.active = false;
		s_sdRecording.store(false, std::memory_order_release);
		cemuLog_log(LogType::Force, "SMB startup cache: could not start the writer thread");
	}
}

// A block just fetched from the network, offered to the recording.
void OfferSdBlock(const std::string& path, uint64_t index, const uint8_t* data, size_t length)
{
	if (!s_sdRecording.load(std::memory_order_acquire))
		return;
	SdRecorder& recorder = s_sdRecorder;
	std::lock_guard<std::mutex> lock(recorder.mutex);
	if (!recorder.active || recorder.path != path)
		return;
	if (std::chrono::steady_clock::now() - recorder.started > kSdRecordWindow ||
	    recorder.accepted + kSmbBlockSize > recorder.budget)
	{
		recorder.active = false;
		recorder.wake.notify_one();
		return;
	}
	// The writer is behind: skip this block rather than hold up the game.
	if (recorder.queuedBytes + length > kSdQueueMax || !recorder.seen.insert(index).second)
		return;
	recorder.queue.emplace_back(index, std::vector<uint8_t>(data, data + length));
	recorder.queuedBytes += length;
	recorder.accepted += kSmbBlockSize;
	recorder.wake.notify_one();
}

// Shutdown: finish the recording with what has arrived (at most kSdQueueMax to write).
void StopSdRecording()
{
	SdRecorder& recorder = s_sdRecorder;
	{
		std::lock_guard<std::mutex> lock(recorder.mutex);
		recorder.stop = true;
	}
	recorder.wake.notify_all();
	if (recorder.thread.joinable())
		recorder.thread.join();
}

struct SmbMount
{
	SmbShare config;
	SmbDevice* device = nullptr;
	smb2_context* context = nullptr;
	bool connected = false;
	std::atomic<SmbConnectionState> state{SmbConnectionState::Disconnected};
	std::atomic_bool retired{false};
	std::mutex ioMutex;
	size_t readAheadBytes = 0;
	std::unordered_map<std::string, struct stat> directoryMetadata;
	// Extra connections for parallel reads. Started after the main connect,
	// stopped (and joined) before the main context is destroyed.
	std::vector<std::unique_ptr<SmbLane>> lanes;
	// Shared across every file of this mount; guarded by ioMutex.
	SmbBlockCache blockCache;
	// Saved startup caches by path, loaded on a file's first read (null = none on
	// the SD card). Guarded by ioMutex.
	std::unordered_map<std::string, std::unique_ptr<SdCacheEntry>> sdCache;
	// Read-only handles kept open after close, for a quick re-open of the same
	// path. Cemu opened the .wux 7 times during one launch, each open+close
	// costing ~200 ms of round trips. Guarded by ioMutex; see ParkHandle.
	struct ParkedHandle
	{
		std::string path;
		smb2fh* handle;
		struct smb2_stat_64 info;
		std::chrono::steady_clock::time_point parkedAt;
	};
	std::vector<ParkedHandle> parked;

	// Closes parked handles: those for `path`, or every one when path is null.
	void CloseParked(const char* path)
	{
		for (auto it = parked.begin(); it != parked.end();)
		{
			if (!path || it->path == path)
			{
				if (context && connected && SmbPoliteClose())
					smb2_close(context, it->handle);
				it = parked.erase(it);
			}
			else
				++it;
		}
	}

	~SmbMount()
	{
		StopLanes(lanes);
		CloseParked(nullptr);
		if (context)
		{
			if (connected && SmbPoliteClose())
				smb2_disconnect_share(context);
			DestroySmbContext(context);
		}
	}
};

// Newlib retains devoptab pointers in open descriptors. Keep registrations at
// stable addresses for the process lifetime; each remount gets a fresh
// tombstone so an old callback can never acquire a replacement connection.
struct SmbDevice
{
	std::string deviceName;
	std::string rootPath;
	devoptab_t devoptab{};
	std::shared_ptr<SmbMount> mount;
};

bool EnsureReadAheadBuffer(SmbFile* file, size_t desired)
{
	desired = std::clamp(desired, kSmbReadAheadMin, kSmbReadAheadMax);
	if (file->readAhead && file->readAheadCapacity >= desired)
		return true;
	const size_t additional = desired - file->readAheadCapacity;
	if (file->mount->readAheadBytes > kSmbReadAheadBudget - additional)
		return false;
	void* resized = std::realloc(file->readAhead, desired);
	if (!resized)
		return false;
	file->readAhead = static_cast<uint8_t*>(resized);
	file->readAheadCapacity = desired;
	file->mount->readAheadBytes += additional;
	return true;
}

void ReleaseReadAheadBuffer(SmbFile* file)
{
	file->cacheStart = 0;
	if (!file->readAhead)
		return;
	std::free(file->readAhead);
	file->readAhead = nullptr;
	file->mount->readAheadBytes -= file->readAheadCapacity;
	file->readAheadCapacity = 0;
	file->readAheadOffset = 0;
	file->readAheadSize = 0;
	file->sequentialReads = 0;
}

// True when [pos, pos+len) is fully served by the current cached block.
// The cache is keyed in FILE space ([cacheStart, cacheStart+readAheadSize)),
// never by the SMB handle offset, so a far-jump seek can never desync it.
bool CacheCovers(const SmbFile* file, uint64_t pos, size_t len)
{
	if (file->readAheadSize == 0)
		return false;
	const uint64_t cacheEnd = file->cacheStart + file->readAheadSize;
	return pos >= file->cacheStart && pos + len <= cacheEnd;
}


int SynchronizeFilePosition(SmbFile* file)
{
	// Reads are smb2_pread (explicit offset) and seeks are pure arithmetic, so the
	// handle offset only matters for smb2_write/smb2_ftruncate. Position the handle
	// before a write; drop the now-stale cache block (it may cover pre-truncate
	// bytes). No-op when nothing is cached, so read-heavy files pay nothing.
	if (file->readAheadSize == 0)
		return 0;
	uint64_t resultPosition = 0;
	const int result = smb2_lseek(file->mount->context, file->handle,
		static_cast<int64_t>(file->position), SEEK_SET, &resultPosition);
	if (result >= 0)
	{
		file->readAheadOffset = 0;
		file->readAheadSize = 0;
	}
	return result;
}

// Positional read of exactly `amount` bytes (fewer only at end of file) on one
// connection. smb2_pread may return short (server max_read_size), so loop.
// Returns the bytes read, or a negative errno when an error left nothing read.
int64_t SerialPread(smb2_context* context, smb2fh* handle, uint8_t* destination,
                    size_t amount, uint64_t offset, size_t maximum)
{
	size_t got = 0;
	while (got < amount)
	{
		const size_t chunk = std::min(amount - got, maximum);
		const int result = smb2_pread(context, handle, destination + got,
		                              static_cast<uint32_t>(chunk), offset + got);
		if (result < 0)
			return got ? static_cast<int64_t>(got) : static_cast<int64_t>(result);
		if (result == 0)
			break; // genuine end-of-file
		got += static_cast<size_t>(result);
	}
	return static_cast<int64_t>(got);
}

// ---- Lanes -----------------------------------------------------------------
// Everything below that takes an SmbLane& runs on that lane's own thread.

void LaneDisconnect(SmbLane& lane)
{
	lane.ready.store(false, std::memory_order_release);
	if (!lane.context)
		return;
	if (SmbPoliteClose())
	{
		for (auto& entry : lane.handles)
			if (entry.second)
				smb2_close(lane.context, entry.second);
		smb2_disconnect_share(lane.context);
	}
	lane.handles.clear();
	DestroySmbContext(lane.context);
	lane.context = nullptr;
}

bool LaneConnect(SmbLane& lane)
{
	lane.context = CreateSmbContext();
	if (!lane.context)
		return false;
	// The same settings as the main connection in MountSmb.
	smb2_set_security_mode(lane.context, SMB2_NEGOTIATE_SIGNING_ENABLED);
	smb2_set_timeout(lane.context, 6);
	const SmbShare& share = lane.config;
	if (!share.user.empty())
		smb2_set_user(lane.context, share.user.c_str());
	if (!share.password.empty())
		smb2_set_password(lane.context, share.password.c_str());
	if (!share.domain.empty())
		smb2_set_domain(lane.context, share.domain.c_str());
	const int connected = smb2_connect_share(lane.context, share.server.c_str(),
	                                         share.share.c_str(),
	                                         share.user.empty() ? nullptr : share.user.c_str());
	if (connected < 0)
	{
		// Counted for LaneRetryDelay: the lane keeps retrying, waiting longer each time.
		++lane.connectFailures;
		DestroySmbContext(lane.context);
		lane.context = nullptr;
		return false;
	}
	lane.connectFailures = 0;
	lane.ready.store(true, std::memory_order_release);
	return true;
}

// A read-only handle for `path` on this lane's connection, opened on first use
// and kept: the game reads the same few files for the whole session.
smb2fh* LaneHandle(SmbLane& lane, const std::string& path)
{
	const auto found = lane.handles.find(path);
	if (found != lane.handles.end())
		return found->second;
	if (lane.handles.size() >= 16)
	{
		for (auto& entry : lane.handles)
			if (entry.second)
				smb2_close(lane.context, entry.second);
		lane.handles.clear();
	}
	smb2fh* handle = smb2_open(lane.context, path.c_str(), O_RDONLY);
	if (handle)
		lane.handles.emplace(path, handle);
	return handle;
}

int64_t LanePread(SmbLane& lane, const std::string& path, uint8_t* destination,
                  size_t amount, uint64_t offset, size_t maximum)
{
	if (!lane.context)
		return -ENOTCONN;
	smb2fh* handle = LaneHandle(lane, path);
	const int64_t result = handle ? SerialPread(lane.context, handle, destination, amount, offset, maximum)
	                              : static_cast<int64_t>(-EIO);
	if (result < 0)
	{
		// Most likely the connection broke. Drop it; the lane reconnects in 2 s
		// and the caller re-reads this chunk on the main connection meanwhile.
		LaneDisconnect(lane);
		lane.nextConnect = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	}
	return result;
}

// Wait before the next connect attempt: 100, 250, 500 ms, then 1, 2, 4, 8 s, then
// 10 s. A flat 10 s cost a lane most of a launch when its first try landed on the
// Tailscale relay-to-direct path switch. The short first steps: lanes often fail
// their FIRST connect with EIO about 15 ms after the mount, then succeed on the
// retry. With a 1 s first
// wait, the disc header (about 3 MB) was read over one connection instead of four.
std::chrono::milliseconds LaneRetryDelay(unsigned failures)
{
	static constexpr long long kDelaysMs[] = {100, 250, 500, 1000, 2000, 4000, 8000};
	const unsigned index = failures ? failures - 1 : 0u;
	constexpr unsigned count = sizeof(kDelaysMs) / sizeof(kDelaysMs[0]);
	return std::chrono::milliseconds(index < count ? kDelaysMs[index] : 10000LL);
}

void LaneMain(SmbLane* lanePointer)
{
	SmbLane& lane = *lanePointer;
	for (;;)
	{
		if (!lane.context && std::chrono::steady_clock::now() >= lane.nextConnect)
		{
			if (!LaneConnect(lane))
				lane.nextConnect = std::chrono::steady_clock::now() + LaneRetryDelay(lane.connectFailures);
		}
		std::function<void(SmbLane&)> job;
		bool stopping = false;
		{
			std::unique_lock<std::mutex> lock(lane.mutex);
			const auto pending = [&] { return lane.stop || static_cast<bool>(lane.job); };
			if (lane.context)
				lane.wake.wait(lock, pending);
			else
				lane.wake.wait_until(lock, lane.nextConnect, pending);
			job = std::move(lane.job);
			lane.job = nullptr;
			stopping = lane.stop;
		}
		// Run a job even when stopping: its caller is waiting for it to report.
		if (job)
			job(lane);
		if (stopping)
			break;
	}
	LaneDisconnect(lane);
}

void StartLanes(SmbMount* mount)
{
	const int extra = std::clamp(s_smbConnections.load(), 1, kSmbMaxConnections) - 1;
	for (int index = 1; index <= extra; ++index)
	{
		auto lane = std::make_unique<SmbLane>();
		lane->index = index;
		lane->config = mount->config;
		SmbLane* raw = lane.get();
		try
		{
			lane->thread = std::thread(LaneMain, raw);
		}
		catch (...)
		{
			cemuLog_log(LogType::Force, "SMB lane {}: could not start a thread", index);
			break;
		}
		mount->lanes.emplace_back(std::move(lane));
	}
}

void StopLanes(std::vector<std::unique_ptr<SmbLane>>& lanes)
{
	for (auto& lane : lanes)
	{
		{
			std::lock_guard<std::mutex> lock(lane->mutex);
			lane->stop = true;
		}
		lane->wake.notify_all();
	}
	for (auto& lane : lanes)
		if (lane->thread.joinable())
			lane->thread.join();
	lanes.clear();
}

// Reads [offset, offset+amount) of `file` into `destination`, split across the
// main connection (this thread) and every ready lane at once. The caller holds
// mount->ioMutex, which is what keeps the lanes alive until every chunk reports.
// Returns the bytes read contiguously from `offset` (short only at end of file),
// or a negative errno when nothing could be read.
int64_t FetchRange(SmbFile* file, uint8_t* destination, size_t amount, uint64_t offset,
                   size_t maximum)
{
	if (file->size != 0)
	{
		if (offset >= file->size)
			return 0;
		amount = static_cast<size_t>(std::min<uint64_t>(amount, file->size - offset));
	}
	SmbMount* mount = file->mount;

	// Only read-only files: a lane's handle could not see this handle's writes.
	std::vector<SmbLane*> ready;
	if ((file->flags & O_ACCMODE) == O_RDONLY && amount >= 2 * kSmbParallelChunkMin)
		for (auto& lane : mount->lanes)
			if (lane->ready.load(std::memory_order_acquire))
				ready.push_back(lane.get());
	if (ready.empty())
		return SerialPread(mount->context, file->handle, destination, amount, offset, maximum);

	size_t chunks = std::min(ready.size() + 1, amount / kSmbParallelChunkMin);
	// Equal chunks, rounded up to 64 KB, so no chunk is a sliver.
	size_t chunkSize = (amount + chunks - 1) / chunks;
	chunkSize = (chunkSize + 0xFFFF) & ~static_cast<size_t>(0xFFFF);
	chunks = (amount + chunkSize - 1) / chunkSize;
	if (chunks < 2)
		return SerialPread(mount->context, file->handle, destination, amount, offset, maximum);

	struct Part
	{
		size_t start;
		size_t length;
		int64_t got;
	};
	std::vector<Part> parts(chunks);
	for (size_t index = 0; index < chunks; ++index)
	{
		parts[index].start = index * chunkSize;
		parts[index].length = std::min(chunkSize, amount - parts[index].start);
		parts[index].got = -ENOTCONN;
	}

	std::mutex doneMutex;
	std::condition_variable doneSignal;
	size_t pending = 0;
	const std::string path(file->path);

	// Chunks 1..n-1 to the lanes. Every capture outlives the job: this function
	// does not return until `pending` is back to zero.
	for (size_t index = 1; index < chunks; ++index)
	{
		SmbLane* lane = ready[index - 1];
		std::lock_guard<std::mutex> lock(lane->mutex);
		if (lane->stop || lane->job)
			continue; // left at -ENOTCONN: read below on the main connection
		Part* part = &parts[index];
		lane->job = [&, part](SmbLane& self)
		{
			const int64_t got = LanePread(self, path, destination + part->start,
			                              part->length, offset + part->start, maximum);
			std::lock_guard<std::mutex> doneLock(doneMutex);
			part->got = got;
			--pending;
			doneSignal.notify_one();
		};
		++pending;
		lane->wake.notify_one();
	}

	// Chunk 0 here, on the main connection, while the lanes work.
	parts[0].got = SerialPread(mount->context, file->handle, destination,
	                           parts[0].length, offset, maximum);
	{
		std::unique_lock<std::mutex> lock(doneMutex);
		doneSignal.wait(lock, [&] { return pending == 0; });
	}

	// A lane chunk that failed (or was never sent) is re-read here, so a broken
	// lane costs time, never data. Short-but-positive is end of file: keep it.
	for (size_t index = 1; index < chunks; ++index)
	{
		Part& part = parts[index];
		if (part.got >= 0)
			continue;
		part.got = SerialPread(mount->context, file->handle, destination + part.start,
		                       part.length, offset + part.start, maximum);
	}

	// Bytes contiguous from the start: stop at the first error or short chunk.
	size_t total = 0;
	for (const Part& part : parts)
	{
		if (part.got < 0)
			return total ? static_cast<int64_t>(total) : part.got;
		total += static_cast<size_t>(part.got);
		if (static_cast<size_t>(part.got) < part.length)
			break;
	}
	return static_cast<int64_t>(total);
}

// The saved startup cache for `file`, loaded on first use; null when there is none
// (and then, for a large game file, this launch starts recording one).
// The caller holds mount->ioMutex.
SdCacheEntry* SdEntryFor(SmbFile* file)
{
	const size_t budget = s_smbStartupCacheBytes.load(std::memory_order_relaxed);
	if (budget == 0 || !file->haveOpenInfo || file->size < kSdMinFileSize)
		return nullptr;
	SmbMount* mount = file->mount;
	const std::string path(file->path);
	auto found = mount->sdCache.find(path);
	if (found == mount->sdCache.end())
	{
		const std::string key = SdCacheKey(mount->config, path);
		auto entry = LoadSdCache(key, file->openInfo);
		if (!entry)
			StartSdRecording(key, path, file->openInfo, budget);
		found = mount->sdCache.emplace(path, std::move(entry)).first;
	}
	return found->second.get();
}

// FetchRange behind the mount's shared block cache. Same contract as FetchRange.
// Read-only files of known size only: anything else goes straight to FetchRange.
// The caller holds mount->ioMutex, which also guards the cache.
int64_t ReadRange(SmbFile* file, uint8_t* destination, size_t amount, uint64_t offset,
                  size_t maximum)
{
	const size_t capacity = s_smbBlockCacheBytes.load(std::memory_order_relaxed);
	if (capacity == 0 || file->size == 0 || (file->flags & O_ACCMODE) != O_RDONLY)
		return FetchRange(file, destination, amount, offset, maximum);
	if (offset >= file->size)
		return 0;
	amount = static_cast<size_t>(std::min<uint64_t>(amount, file->size - offset));
	if (amount == 0)
		return 0;

	SmbBlockCache& cache = file->mount->blockCache;
	const std::string path(file->path);
	const uint64_t size = file->size;
	const uint64_t end = offset + amount;
	const uint64_t firstBlock = offset / kSmbBlockSize;
	const uint64_t lastBlock = (end - 1) / kSmbBlockSize;

	// Copies the part of block `index` that overlaps the request.
	const auto copyOut = [&](uint64_t index, const uint8_t* data, size_t length)
	{
		const uint64_t blockStart = index * kSmbBlockSize;
		const uint64_t from = std::max(blockStart, offset);
		const uint64_t to = std::min(blockStart + length, end);
		if (to > from)
			std::memcpy(destination + (from - offset), data + (from - blockStart),
			            static_cast<size_t>(to - from));
	};

	// Find the first and last missing blocks, serving cached ones as we go. Cached
	// blocks between those two are fetched again: one contiguous read is cheaper
	// than a round trip per gap. A block missing from memory but saved in the
	// startup cache on the SD card is read from there (and kept in memory).
	SdCacheEntry* sd = SdEntryFor(file);
	std::vector<uint8_t> sdBlock;
	uint64_t firstMissing = UINT64_MAX;
	uint64_t lastMissing = 0;
	for (uint64_t index = firstBlock; index <= lastBlock; ++index)
	{
		const SmbBlockCache::Block* block = cache.Find(path, index, size);
		const uint64_t blockStart = index * kSmbBlockSize;
		const size_t expected = static_cast<size_t>(std::min<uint64_t>(kSmbBlockSize, size - blockStart));
		if (block && block->data.size() == expected)
		{
			copyOut(index, block->data.data(), expected);
			continue;
		}
		if (sd)
		{
			const auto slot = sd->slots.find(index);
			if (slot != sd->slots.end())
			{
				sdBlock.resize(kSmbBlockSize);
				if (ReadSdBlock(sd, slot->second, sdBlock.data(), expected))
				{
					copyOut(index, sdBlock.data(), expected);
					cache.Insert(path, index, size, sdBlock.data(), expected, capacity);
					continue;
				}
				// Unreadable: stop using this file for the rest of the session.
				cemuLog_log(LogType::Force, "SMB startup cache: read failed for {}; not used any more", path);
				file->mount->sdCache[path].reset();
				sd = nullptr;
			}
		}
		if (firstMissing == UINT64_MAX)
			firstMissing = index;
		lastMissing = index;
	}
	if (firstMissing == UINT64_MAX)
		return static_cast<int64_t>(amount);

	// Fetch whole blocks [firstMissing, lastMissing], so every byte fetched can be
	// kept. This rounds the read out to 64 KB at each end (at most 128 KB extra).
	const uint64_t spanStart = firstMissing * kSmbBlockSize;
	const uint64_t spanEnd = std::min<uint64_t>((lastMissing + 1) * kSmbBlockSize, size);
	const size_t spanLength = static_cast<size_t>(spanEnd - spanStart);
	const bool direct = spanStart == offset && spanEnd == end;
	std::vector<uint8_t> scratch;
	uint8_t* target = destination + (spanStart - offset);
	if (!direct)
	{
		try
		{
			scratch.resize(spanLength);
		}
		catch (...)
		{
			// No memory for the bounce buffer: read exactly what was asked, uncached.
			return FetchRange(file, destination, amount, offset, maximum);
		}
		target = scratch.data();
	}
	const int64_t got = FetchRange(file, target, spanLength, spanStart, maximum);
	const uint64_t fetchedEnd = spanStart + static_cast<uint64_t>(got > 0 ? got : 0);
	if (got > 0)
	{
		if (!direct)
		{
			const uint64_t from = std::max(spanStart, offset);
			const uint64_t to = std::min(fetchedEnd, end);
			if (to > from)
				std::memcpy(destination + (from - offset), target + (from - spanStart),
				            static_cast<size_t>(to - from));
		}
		// Keep every block that arrived whole (or whole up to end of file).
		for (uint64_t index = firstMissing; index <= lastMissing; ++index)
		{
			const uint64_t blockStart = index * kSmbBlockSize;
			const size_t length = static_cast<size_t>(std::min<uint64_t>(kSmbBlockSize, size - blockStart));
			if (blockStart + length > fetchedEnd)
				break;
			cache.Insert(path, index, size, target + (blockStart - spanStart), length, capacity);
			OfferSdBlock(path, index, target + (blockStart - spanStart), length);
		}
	}
	// Bytes after the span were cached and already copied, so a complete fetch
	// means the whole request is in `destination`.
	if (fetchedEnd >= spanEnd)
		return static_cast<int64_t>(amount);
	// Short or failed fetch: report what is contiguous from `offset`.
	if (fetchedEnd > offset)
		return static_cast<int64_t>(std::min(fetchedEnd, end) - offset);
	return got < 0 ? got : 0;
}

std::mutex s_mountMutex;
std::vector<std::shared_ptr<SmbMount>> s_smbMounts;
std::vector<std::unique_ptr<SmbDevice>> s_smbDevices;
std::atomic_bool s_usbInitialized{false};
std::mutex s_usbInitMutex;
std::atomic<uint64_t> s_usbGeneration{0};
std::mutex s_usbMutex;
std::vector<UsbHsFsDevice> s_usbDevices;
std::mutex s_usbCallbackMutex;
UsbStatusCallback s_usbCallback = nullptr;
void* s_usbCallbackData = nullptr;

void usbStatusChanged(const UsbHsFsDevice* devices, u32 count, void*)
{
	{
		std::lock_guard<std::mutex> lock(s_usbMutex);
		s_usbDevices.clear();
		if (devices && count)
			s_usbDevices.assign(devices, devices + count);
		s_usbGeneration.fetch_add(1, std::memory_order_release);
	}
	std::lock_guard<std::mutex> callbackLock(s_usbCallbackMutex);
	if (s_usbCallback)
		s_usbCallback(s_usbCallbackData);
}

void hashBytes(uint64_t& hash, const void* data, size_t size)
{
	const auto* bytes = static_cast<const uint8_t*>(data);
	for (size_t index = 0; index < size; ++index) { hash ^= bytes[index]; hash *= 1099511628211ULL; }
}
template <typename T> void hashInteger(uint64_t& hash, T value)
{
	for (size_t index = 0; index < sizeof(T); ++index) { const uint8_t byte = value & 0xff; hashBytes(hash, &byte, 1); value >>= 8; }
}
template <size_t Size> void hashText(uint64_t& hash, const char (&text)[Size])
{
	hashBytes(hash, text, strnlen(text, Size)); const uint8_t separator = 0; hashBytes(hash, &separator, 1);
}
std::string formatUsbId(const char* prefix, uint64_t hash)
{
	char text[32]; std::snprintf(text, sizeof(text), "%s-%016llx", prefix, static_cast<unsigned long long>(hash)); return text;
}
std::string usbPhysicalId(const UsbHsFsDevice& device)
{
	uint64_t hash = 14695981039346656037ULL; hashInteger(hash, device.vid); hashInteger(hash, device.pid); hashText(hash, device.serial_number);
	if (!device.serial_number[0]) { hashText(hash, device.manufacturer); hashText(hash, device.product_name); hashInteger(hash, device.capacity); }
	return formatUsbId("usbdev", hash);
}
std::string usbVolumeId(const UsbHsFsDevice& device)
{
	uint64_t hash = 14695981039346656037ULL; const std::string physical = usbPhysicalId(device); hashBytes(hash, physical.data(), physical.size());
	hashInteger(hash, device.lun); hashInteger(hash, device.fs_idx); hashInteger(hash, device.fs_type); hashInteger(hash, device.capacity); return formatUsbId("usbvol", hash);
}
Location makeUsbLocation(const UsbHsFsDevice& device)
{
	Location location; location.id=usbVolumeId(device); location.physicalId=usbPhysicalId(device); location.mountAlias=device.name; location.path=device.name;
	if (!location.path.empty() && location.path.back()!='/') location.path+='/';
	location.serialNumber.assign(device.serial_number,strnlen(device.serial_number,sizeof(device.serial_number)));
	location.vendorId=device.vid; location.productId=device.pid; location.lun=device.lun; location.partition=device.fs_idx;
	location.filesystemType=device.fs_type; location.capacity=device.capacity;
	const uint64_t gib=device.capacity/(1024ULL*1024ULL*1024ULL); char label[256];
	std::snprintf(label,sizeof(label),"%s - %s%s%s (%llu GiB)",device.name,LIBUSBHSFS_FS_TYPE_STR(device.fs_type),device.product_name[0]?" - ":"",device.product_name,static_cast<unsigned long long>(gib));
	location.label=label; return location;
}

int fail(_reent* reent, int error)
{
	reent->_errno = error > 0 ? error : EIO;
	return -1;
}

std::string trim(std::string value)
{
	const auto first = value.find_first_not_of(" \t\r\n");
	if (first == std::string::npos)
		return {};
	const auto last = value.find_last_not_of(" \t\r\n");
	return value.substr(first, last - first + 1);
}

bool validId(const std::string& id)
{
	if (id.empty() || id.size() > 16)
		return false;
	return std::all_of(id.begin(), id.end(), [](unsigned char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		       (c >= '0' && c <= '9') || c == '_';
	});
}

std::string deviceNameForId(const std::string& id)
{
	return validId(id) ? "cemusmb_" + id : std::string{};
}

bool fixPath(const char* source, char* destination, size_t destinationSize)
{
	if (!source || !destination || destinationSize == 0)
		return false;
	const char* colon = std::strchr(source, ':');
	if (!colon)
		return false;
	const char* input = colon + 1;
	while (*input == '/')
		++input;

	size_t length = 0;
	bool slash = false;
	for (; *input; ++input)
	{
		if (*input == '/')
		{
			if (slash)
				continue;
			slash = true;
		}
		else
		{
			slash = false;
		}
		if (length + 1 >= destinationSize)
			return false;
		destination[length++] = *input;
	}
	while (length && destination[length - 1] == '/')
		--length;
	destination[length] = '\0';
	return true;
}

bool isRootPath(const char* path)
{
	const char* colon = path ? std::strchr(path, ':') : nullptr;
	if (!colon)
		return false;
	++colon;
	while (*colon == '/')
		++colon;
	return *colon == '\0';
}

void fillStat(struct stat* output, const struct smb2_stat_64& input)
{
	std::memset(output, 0, sizeof(*output));
	switch (input.smb2_type)
	{
	case SMB2_TYPE_FILE:
		output->st_mode = S_IFREG | 0666;
		break;
	case SMB2_TYPE_DIRECTORY:
		output->st_mode = S_IFDIR | 0777;
		break;
	case SMB2_TYPE_LINK:
		output->st_mode = S_IFLNK | 0777;
		break;
	default:
		output->st_mode = S_IFREG | 0444;
		break;
	}
	output->st_ino = input.smb2_ino;
	output->st_nlink = input.smb2_nlink ? input.smb2_nlink : 1;
	output->st_size = static_cast<off_t>(input.smb2_size);
	output->st_atime = input.smb2_atime;
	output->st_mtime = input.smb2_mtime;
	output->st_ctime = input.smb2_ctime;
	output->st_blksize = 65536;
}

std::shared_ptr<SmbMount> mountFrom(_reent* reent)
{
	auto* device = reent ? static_cast<SmbDevice*>(reent->deviceData) : nullptr;
	if (!device)
		return {};
	std::lock_guard<std::mutex> lock(s_mountMutex);
	auto mount = device->mount;
	if (!mount || mount->retired.load(std::memory_order_acquire))
		return {};
	return mount;
}

std::shared_ptr<SmbMount> mountFrom(const SmbFile* file)
{
	return file && file->lifetime ? *file->lifetime : std::shared_ptr<SmbMount>{};
}

std::shared_ptr<SmbMount> mountFrom(const SmbDir* directory)
{
	return directory && directory->lifetime ? *directory->lifetime : std::shared_ptr<SmbMount>{};
}

bool pinMount(SmbFile* file, std::shared_ptr<SmbMount> mount)
{
	file->lifetime = new (std::nothrow) std::shared_ptr<SmbMount>(std::move(mount));
	if (!file->lifetime)
		return false;
	file->mount = file->lifetime->get();
	return true;
}

bool pinMount(SmbDir* directory, std::shared_ptr<SmbMount> mount)
{
	directory->lifetime = new (std::nothrow) std::shared_ptr<SmbMount>(std::move(mount));
	if (!directory->lifetime)
		return false;
	directory->mount = directory->lifetime->get();
	return true;
}

void releaseMount(SmbFile* file)
{
	auto* lifetime = file->lifetime;
	*file = {};
	delete lifetime;
}

void releaseMount(SmbDir* directory)
{
	auto* lifetime = directory->lifetime;
	*directory = {};
	delete lifetime;
}

bool retired(const SmbMount* mount)
{
	return !mount || mount->retired.load(std::memory_order_acquire);
}

bool reopenFileUnlocked(SmbFile* file)
{
	if (!file || retired(file->mount) || !file->mount->context)
		return false;
	// Never replay creation-time flags after a connection loss: doing so can
	// truncate a partial copy or make an O_EXCL descriptor unrecoverable.
	const int openFlags=file->openedOnce ? file->flags & ~(O_CREAT|O_EXCL|O_TRUNC) : file->flags;
	file->handle=smb2_open(file->mount->context,file->path,openFlags);
	if(!file->handle) return false;
	file->openedOnce=true;
	if(file->position){
		uint64_t actual=0;
		if(smb2_lseek(file->mount->context,file->handle,static_cast<int64_t>(file->position),SEEK_SET,&actual)<0||actual!=file->position){
			smb2_close(file->mount->context,file->handle); file->handle=nullptr; return false;
		}
	}
	return true;
}

// Handle parking (see SmbMount::parked). At most 4 handles, each for at most 30 s,
// so a game file on the server is not held open long after Cemu let go of it.
constexpr size_t kSmbMaxParked = 4;
constexpr auto kSmbParkTime = std::chrono::seconds(30);

// Plain read-only opens only: these are the ones whose handle and stat can be
// reused, and whose fstat can be answered from the open-time stat.
bool ParkableFlags(int flags)
{
	return (flags & (O_ACCMODE | O_CREAT | O_TRUNC | O_EXCL | O_APPEND)) == O_RDONLY;
}

void PruneParked(SmbMount* mount)
{
	const auto now = std::chrono::steady_clock::now();
	for (auto it = mount->parked.begin(); it != mount->parked.end();)
	{
		if (now - it->parkedAt > kSmbParkTime)
		{
			if (mount->context && mount->connected)
				smb2_close(mount->context, it->handle);
			it = mount->parked.erase(it);
		}
		else
			++it;
	}
}

int smbOpen(_reent* reent, void* state, const char* source, int flags, int)
{
	auto mount = mountFrom(reent);
	auto* file = static_cast<SmbFile*>(state);
	std::memset(file, 0, sizeof(*file));
	if (!mount)
		return fail(reent, ENODEV);
	char path[PATH_MAX]{};
	if (!fixPath(source, path, sizeof(path)))
		return fail(reent, ENAMETOOLONG);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (retired(mount.get()) || !pinMount(file, mount))
		return fail(reent, retired(mount.get()) ? ENODEV : ENOMEM);
	file->flags = flags;
	PruneParked(mount.get());
	// Opening for writing: whatever the block cache holds for this path may go
	// stale, and a parked read handle would report the old size.
	if (!ParkableFlags(flags))
	{
		mount->blockCache.ErasePath(path);
		mount->sdCache.erase(path);
		mount->CloseParked(path);
	}
	std::snprintf(file->path, sizeof(file->path), "%s", path);
	// A read-only re-open of a path closed moments ago takes the parked handle and
	// its stat: no open, no fstat, no round trip at all.
	bool reused = false;
	if (ParkableFlags(flags))
	{
		for (auto it = mount->parked.begin(); it != mount->parked.end(); ++it)
		{
			if (it->path != path)
				continue;
			file->handle = it->handle;
			file->openInfo = it->info;
			file->haveOpenInfo = true;
			file->openedOnce = true;
			if (it->info.smb2_size > 0)
				file->size = static_cast<uint64_t>(it->info.smb2_size);
			mount->parked.erase(it);
			reused = true;
			break;
		}
	}
	if (!reused)
	{
		if (!reopenFileUnlocked(file))
		{
			releaseMount(file);
			return fail(reent, EIO);
		}
		// Capture end-of-file size once, at open. Backs pure-arithmetic seeks and the
		// pos>=size short-circuit in smbRead. smb2_fstat reports smb2_size (EOF), not
		// allocation size. On failure leave size=0 (reads stay unbounded, safe default).
		struct smb2_stat_64 openInfo{};
		if (smb2_fstat(mount->context, file->handle, &openInfo) >= 0)
		{
			file->openInfo = openInfo;
			file->haveOpenInfo = true;
			if (openInfo.smb2_size > 0)
				file->size = static_cast<uint64_t>(openInfo.smb2_size);
		}
	}
	if (flags & O_APPEND)
	{
		uint64_t position = 0;
		const int result = smb2_lseek(mount->context, file->handle, 0, SEEK_END, &position);
		if (result < 0)
		{
			smb2_close(mount->context, file->handle);
			releaseMount(file);
			return fail(reent, -result);
		}
		file->position = position;
	}
	reent->_errno = 0;
	return 0;
}

int smbClose(_reent* reent, void* state)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount = mountFrom(file);
	if (!mount)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	ReleaseReadAheadBuffer(file);
	int result = 0;
	if (!retired(mount.get()) && file->handle)
	{
		if (ParkableFlags(file->flags) && file->haveOpenInfo && mount->connected)
		{
			// Keep the handle for a quick re-open (SmbMount::parked).
			PruneParked(mount.get());
			if (mount->parked.size() >= kSmbMaxParked)
			{
				smb2_close(mount->context, mount->parked.front().handle);
				mount->parked.erase(mount->parked.begin());
			}
			mount->parked.push_back({file->path, file->handle, file->openInfo,
			                         std::chrono::steady_clock::now()});
		}
		else
			result = smb2_close(mount->context, file->handle);
	}
	file->handle = nullptr;
	releaseMount(file);
	if (result < 0)
		return fail(reent, -result);
	reent->_errno = 0;
	return 0;
}

ssize_t smbRead(_reent* reent, void* state, char* output, size_t length)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount=mountFrom(file);
	if (!mount || !file->handle)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if(retired(mount.get())) return fail(reent,ENODEV);

	// pos>=size is a clean EOF: return 0 WITHOUT touching the server. (size==0
	// means unknown, so we never short-circuit and just read until the server
	// reports EOF.)
	if (file->size != 0 && file->position >= file->size)
	{
		reent->_errno = 0;
		return 0;
	}

	const size_t maximum = std::max<size_t>(1, smb2_get_max_read_size(file->mount->context));
	size_t total = 0;

	// 1) Serve whatever the cached block already covers (file-space hit).
	if (CacheCovers(file, file->position, std::min<uint64_t>(length, kSmbReadAheadMax)))
	{
		const uint64_t cacheEnd = file->cacheStart + file->readAheadSize;
		const size_t available = static_cast<size_t>(
			std::min<uint64_t>(cacheEnd - file->position, length));
		const size_t offsetInCache = static_cast<size_t>(file->position - file->cacheStart);
		std::memcpy(output, file->readAhead + offsetInCache, available);
		file->position += available;
		total += available;
	}
	// If the cache fully served the request we are done; otherwise the fill loop
	// below handles the remainder (straddle case: cache hit part + pread part).
	if (total == length)
	{
		reent->_errno = 0;
		return static_cast<ssize_t>(total);
	}

	// 2) Fill the remainder with positional reads. smb2_pread carries an explicit
	// offset, so the SMB handle's own offset is irrelevant: a far-jump seek can
	// never desync the read. This is the core fix for the WUX dedup pattern.
	while (total < length)
	{
		const size_t remaining = length - total;
		const uint64_t readPos = file->position;

		// EOF short-circuit inside the fill loop too.
		if (file->size != 0 && readPos >= file->size)
			break;

		// Clamp to EOF so a request straddling the end returns the partial bytes
		// (server reports STATUS_END_OF_FILE only when offset >= size).
		size_t want = remaining;
		if (file->size != 0)
		{
			const uint64_t toEnd = file->size - readPos;
			if (toEnd < want)
				want = static_cast<size_t>(toEnd);
		}
		if (want == 0)
			break;

		// Read-ahead path: fetch a whole block into the cache, then serve from it.
		// Only for sequential-ish access; a far-jump miss reads exactly what was
		// asked and leaves the cache alone (so the jump-back hits).
		const bool sequential = (file->readAheadSize == 0) ||
			(file->position == file->cacheStart + file->readAheadSize);
		// With SERIAL requests, throughput is bytes per request / RTT, and `maximum`
		// (smb2_get_max_read_size) bounds each chunk anyway.
		// The ramp: 64 KB for the first fill, then 1 MB, 2 MB, 4 MB.
		// It used to double from 64 KB (64, 128, 256, 512 KB, 1, 2, 4 MB): seven
		// round trips of about 70 ms each on a mobile-broadband tailnet before a stream ran
		// at full size, and each launch starts several streams. The first fill stays
		// small on purpose: scattered reads (the disc header walk) each start a new
		// "stream" and never get a second sequential read, and on this path a 1 MB
		// read costs about twice a 64 KB one. A second read that continues exactly
		// where the first ended proves the stream, and only then does it grow.
		const size_t target = file->sequentialReads == 0
			? kSmbReadAheadMin
			: std::min(kSmbReadAheadMax,
			           kSmbReadAheadRampStart << std::min(file->sequentialReads - 1, 6u));
		// kSmbReadAheadMin, so a strict `<` made the cache UNREACHABLE for the whole
		// disc path (measured: hits=0, 8329 round trips for 275 MB at ~3.2 MB/s vs
		// ~9 MB/s on the LAN). With `<=` a 64 KB read fills a 64 KB block and the
		// following sequential reads are served from it while `target` grows to 512 KB.
		const bool useCache = sequential && remaining <= target &&
			EnsureReadAheadBuffer(file, target);

		const size_t amount = useCache ? std::min(target, maximum) : std::min(want, maximum);
		uint8_t* destination = useCache ? file->readAhead : reinterpret_cast<uint8_t*>(output + total);

		// Fetch `amount` bytes at readPos. ReadRange splits a large read across the
		// main connection and the lanes; a small one (or a read-only lane-less
		// mount) is the old serial smb2_pread loop.
		const int64_t fetched = ReadRange(file, destination, amount, readPos, maximum);
		if (fetched < 0)
		{
			// Negative = -errno, with nothing read. Never turn it into 0 (silent
			// EOF): report what earlier passes delivered, or fail.
			if (total)
			{
				reent->_errno = 0;
				return static_cast<ssize_t>(total);
			}
			return fail(reent, static_cast<int>(-fetched));
		}
		const size_t got = static_cast<size_t>(fetched);

		if (useCache)
		{
			// Commit the cache block only after a successful fill, and record the
			// ACTUAL bytes received (cacheEnd = cacheStart + got), never the request.
			file->cacheStart = readPos;
			file->readAheadSize = got;
			// 6, not 3: `target` is kSmbReadAheadMin << sequentialReads, so a cap of 3
			// held the read-ahead at 64 KB << 3 = 512 KB and kSmbReadAheadMax (4 MB)
			// was never reached.
			file->sequentialReads = std::min(file->sequentialReads + 1, 6u);
			// Serve the requested portion out of the freshly filled cache.
			const size_t copied = std::min(remaining, got);
			std::memcpy(output + total, file->readAhead, copied);
			file->position = readPos + copied;
			total += copied;
			// If the block undersupplied (short at EOF), stop; else loop to fill.
			if (got < amount)
				break;
		}
		else
		{
			// No cache: bytes are already in output+total. Just advance.
			// The cached block is now STALE: this read bypassed it, so the next
			// read would still see readAheadSize != 0 and `sequential` would stay
			// false forever (position != cacheEnd), killing the cache for the rest
			// of the session. Measured before this fix: exactly one 64 KB fill per
			// session and hits=0 every time. Drop it so the next read can refill.
			file->readAheadSize = 0;
			file->cacheStart = 0;
			file->sequentialReads = 0;
			file->position = readPos + got;
			total += got;
			if (got < amount)
				break; // short at EOF or server cap
		}
	}

	reent->_errno = 0;
	return static_cast<ssize_t>(total);
}

ssize_t smbWrite(_reent* reent, void* state, const char* input, size_t length)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount=mountFrom(file);
	if (!mount || !file->handle)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if(retired(mount.get())) return fail(reent,ENODEV);
	const int synchronized = SynchronizeFilePosition(file);
	if (synchronized < 0)
		return fail(reent, -synchronized);
	const size_t maximum = std::max<size_t>(1, smb2_get_max_write_size(file->mount->context));
	size_t total = 0;
	// A reader may have cached this path since our open: drop it before writing.
	if (length)
	{
		mount->blockCache.ErasePath(file->path);
		mount->sdCache.erase(file->path);
	}
	if(length && (file->flags&O_APPEND)){
		uint64_t end=0; const int seek=smb2_lseek(file->mount->context,file->handle,0,SEEK_END,&end);
		if(seek<0) return fail(reent,-seek);
		file->position=end;
	}
	while (total < length)
	{
		const size_t amount = std::min(length - total, maximum);
		const int result = smb2_write(file->mount->context, file->handle,
		                              reinterpret_cast<const uint8_t*>(input + total), amount);
		if (result < 0)
			return total ? static_cast<ssize_t>(total) : fail(reent, -result);
		if (result == 0)
			return total ? static_cast<ssize_t>(total) : fail(reent, EIO);
		total += static_cast<size_t>(result);
		file->position += static_cast<size_t>(result);
	}
	reent->_errno = 0;
	return static_cast<ssize_t>(total);
}

off_t smbSeek(_reent* reent, void* state, off_t position, int origin)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount=mountFrom(file);
	if (!mount || !file->handle)
	{
		fail(reent, EBADF);
		return static_cast<off_t>(-1);
	}
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if(retired(mount.get())){fail(reent,ENODEV);return static_cast<off_t>(-1);}

	// Pure arithmetic. The cached block is keyed in FILE space (cacheStart), and
	// reads use smb2_pread with an explicit offset, so the SMB handle's offset is
	// never consulted here. This removes the old handle-desync bug entirely:
	// SEEK_END uses the stored EOF size; we never call smb2_lseek.
	int64_t base = 0;
	if (origin == SEEK_SET)
		base = 0;
	else if (origin == SEEK_CUR)
		base = static_cast<int64_t>(file->position);
	else if (origin == SEEK_END)
		base = static_cast<int64_t>(file->size); // stored EOF size (0 if unknown)
	else
	{
		fail(reent, EINVAL);
		return static_cast<off_t>(-1);
	}

	if (position > 0 && base > LLONG_MAX - position)
	{
		fail(reent, EOVERFLOW);
		return static_cast<off_t>(-1);
	}
	const int64_t target = base + position;
	if (target < 0)
	{
		fail(reent, EINVAL);
		return static_cast<off_t>(-1);
	}

	// Seeking never invalidates the cache: a later read either hits the block
	// (if the target falls inside it) or misses and pread's from the new offset.
	// Resetting readAheadOffset/size here was the old (handle-sequential) design;
	// pread makes it unnecessary and keeping the block lets jump-back reads hit.
	file->position = static_cast<uint64_t>(target);
	file->readAheadOffset = 0;
	reent->_errno = 0;
	return static_cast<off_t>(target);
}

int smbFstat(_reent* reent, void* state, struct stat* output)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount=mountFrom(file);
	if (!mount || !file->handle || !output)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if(retired(mount.get())) return fail(reent,ENODEV);
	// A plain read-only file: answer from the stat taken at open, no round trip.
	if (file->haveOpenInfo && ParkableFlags(file->flags))
	{
		fillStat(output, file->openInfo);
		reent->_errno = 0;
		return 0;
	}
	struct smb2_stat_64 info{};
	const int result = smb2_fstat(file->mount->context, file->handle, &info);
	if (result < 0)
		return fail(reent, -result);
	fillStat(output, info);
	reent->_errno = 0;
	return 0;
}

int smbStat(_reent* reent, const char* source, struct stat* output)
{
	auto mount = mountFrom(reent);
	if (!mount || !output)
		return fail(reent, EINVAL);
	if (isRootPath(source))
	{
		std::memset(output, 0, sizeof(*output));
		output->st_mode = S_IFDIR | 0777;
		output->st_nlink = 1;
		reent->_errno = 0;
		return 0;
	}
	char path[PATH_MAX]{};
	if (!fixPath(source, path, sizeof(path)))
		return fail(reent, ENAMETOOLONG);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (retired(mount.get()) || !mount->context)
		return fail(reent, ENODEV);
	struct smb2_stat_64 info{};
	const int result = smb2_stat(mount->context, path, &info);
	if (result < 0)
		return fail(reent, -result);
	fillStat(output, info);
	reent->_errno = 0;
	return 0;
}

template <typename Operation>
int pathOperation(_reent* reent, const char* source, Operation operation)
{
	auto mount = mountFrom(reent);
	if (!mount)
		return fail(reent, ENODEV);
	char path[PATH_MAX]{};
	if (!fixPath(source, path, sizeof(path)))
		return fail(reent, ENAMETOOLONG);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (retired(mount.get()) || !mount->context)
		return fail(reent, ENODEV);
	mount->blockCache.ErasePath(path);
	mount->sdCache.erase(path);
	mount->CloseParked(path); // a parked handle would block a delete on the server
	const int result = operation(mount.get(), path);
	if (result < 0)
		return fail(reent, -result);
	reent->_errno = 0;
	return 0;
}

int smbUnlink(_reent* reent, const char* path)
{
	return pathOperation(reent, path, [](SmbMount* mount, const char* fixed) {
		return smb2_unlink(mount->context, fixed);
	});
}

int smbMkdir(_reent* reent, const char* path, int)
{
	return pathOperation(reent, path, [](SmbMount* mount, const char* fixed) {
		return smb2_mkdir(mount->context, fixed);
	});
}

int smbRmdir(_reent* reent, const char* path)
{
	return pathOperation(reent, path, [](SmbMount* mount, const char* fixed) {
		return smb2_rmdir(mount->context, fixed);
	});
}

int smbRename(_reent* reent, const char* source, const char* destination)
{
	auto mount = mountFrom(reent);
	if (!mount)
		return fail(reent, ENODEV);
	char oldPath[PATH_MAX]{}, newPath[PATH_MAX]{};
	if (!fixPath(source, oldPath, sizeof(oldPath)) ||
	    !fixPath(destination, newPath, sizeof(newPath)))
		return fail(reent, ENAMETOOLONG);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (retired(mount.get()) || !mount->context)
		return fail(reent, ENODEV);
	mount->blockCache.ErasePath(oldPath);
	mount->blockCache.ErasePath(newPath);
	mount->sdCache.erase(oldPath);
	mount->sdCache.erase(newPath);
	mount->CloseParked(oldPath); // a parked handle would block the rename on the server
	mount->CloseParked(newPath);
	const int result = smb2_rename(mount->context, oldPath, newPath);
	if (result < 0)
		return fail(reent, -result);
	reent->_errno = 0;
	return 0;
}

DIR_ITER* smbDirOpen(_reent* reent, DIR_ITER* state, const char* source)
{
	auto mount = mountFrom(reent);
	auto* directory = state ? static_cast<SmbDir*>(state->dirStruct) : nullptr;
	if (!mount || !directory)
	{
		fail(reent, EINVAL);
		return nullptr;
	}
	std::memset(directory, 0, sizeof(*directory));
	char path[PATH_MAX]{};
	if (!fixPath(source, path, sizeof(path)))
	{
		fail(reent, ENAMETOOLONG);
		return nullptr;
	}
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (retired(mount.get()) || !pinMount(directory, mount))
	{
		fail(reent, retired(mount.get()) ? ENODEV : ENOMEM);
		return nullptr;
	}
	directory->handle = smb2_opendir(mount->context, path);
	if (!directory->handle)
	{
		releaseMount(directory);
		fail(reent, EIO);
		return nullptr;
	}
	directory->entries = new (std::nothrow) std::vector<SmbDir::CachedEntry>();
	if (!directory->entries)
	{
		smb2_closedir(mount->context, directory->handle);
		releaseMount(directory);
		fail(reent, ENOMEM);
		return nullptr;
	}
	while (const struct smb2dirent* entry = smb2_readdir(mount->context, directory->handle))
	{
		SmbDir::CachedEntry cached{};
		std::snprintf(cached.name, sizeof(cached.name), "%s", entry->name);
		fillStat(&cached.info, entry->st);
		directory->entries->push_back(cached);
		std::string child(path);
		if (!child.empty()) child += '/';
		child += entry->name;
		mount->directoryMetadata[std::move(child)] = cached.info;
	}
	directory->index = 0;
	reent->_errno = 0;
	return state;
}

int smbDirReset(_reent* reent, DIR_ITER* state)
{
	auto* directory = state ? static_cast<SmbDir*>(state->dirStruct) : nullptr;
	auto mount=mountFrom(directory);
	if (!mount || !directory->handle || !directory->entries)
		return fail(reent, EBADF);
	if(retired(mount.get())) return fail(reent,ENODEV);
	directory->index = 0;
	reent->_errno = 0;
	return 0;
}

int smbDirNext(_reent* reent, DIR_ITER* state, char* name, struct stat* output)
{
	auto* directory = state ? static_cast<SmbDir*>(state->dirStruct) : nullptr;
	auto mount=mountFrom(directory);
	if (!mount || !directory->handle || !directory->entries || !name || !output)
		return fail(reent, EBADF);
	if(retired(mount.get())) return fail(reent,ENODEV);
	if (directory->index >= directory->entries->size())
		return fail(reent, ENOENT);
	const SmbDir::CachedEntry& entry = (*directory->entries)[directory->index++];
	std::snprintf(name, NAME_MAX, "%s", entry.name);
	*output = entry.info;
	reent->_errno = 0;
	return 0;
}

int smbDirClose(_reent* reent, DIR_ITER* state)
{
	auto* directory = state ? static_cast<SmbDir*>(state->dirStruct) : nullptr;
	auto mount = mountFrom(directory);
	if (!mount)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (!retired(mount.get()) && directory->handle)
		smb2_closedir(mount->context, directory->handle);
	delete directory->entries;
	releaseMount(directory);
	reent->_errno = 0;
	return 0;
}

int smbStatvfs(_reent* reent, const char* source, struct statvfs* output)
{
	auto mount = mountFrom(reent);
	if (!mount || !output)
		return fail(reent, EINVAL);
	char path[PATH_MAX]{};
	if (!fixPath(source, path, sizeof(path)))
		return fail(reent, ENAMETOOLONG);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if (retired(mount.get()) || !mount->context)
		return fail(reent, ENODEV);
	struct smb2_statvfs info{};
	const int result = smb2_statvfs(mount->context, path, &info);
	if (result < 0)
		return fail(reent, -result);
	std::memset(output, 0, sizeof(*output));
	output->f_bsize = info.f_bsize;
	output->f_frsize = info.f_frsize;
	output->f_blocks = info.f_blocks;
	output->f_bfree = info.f_bfree;
	output->f_bavail = info.f_bavail;
	output->f_files = info.f_files;
	output->f_ffree = info.f_ffree;
	output->f_favail = info.f_favail;
	output->f_fsid = info.f_fsid;
	output->f_flag = info.f_flag;
	output->f_namemax = info.f_namemax;
	reent->_errno = 0;
	return 0;
}

int smbTruncate(_reent* reent, void* state, off_t length)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount=mountFrom(file);
	if (!mount || !file->handle)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if(retired(mount.get())) return fail(reent,ENODEV);
	const int synchronized = SynchronizeFilePosition(file);
	if (synchronized < 0)
		return fail(reent, -synchronized);
	mount->blockCache.ErasePath(file->path);
	mount->sdCache.erase(file->path);
	const int result = smb2_ftruncate(file->mount->context, file->handle, length);
	if (result < 0)
		return fail(reent, -result);
	reent->_errno = 0;
	return 0;
}

int smbSync(_reent* reent, void* state)
{
	auto* file = static_cast<SmbFile*>(state);
	auto mount=mountFrom(file);
	if (!mount || !file->handle)
		return fail(reent, EBADF);
	std::lock_guard<std::mutex> lock(mount->ioMutex);
	if(retired(mount.get())) return fail(reent,ENODEV);
	const int result = smb2_fsync(file->mount->context, file->handle);
	if (result < 0)
		return fail(reent, -result);
	reent->_errno = 0;
	return 0;
}

std::unordered_map<std::string, std::string> readIni(const std::string& path)
{
	std::unordered_map<std::string, std::string> values;
	FILE* file = std::fopen(path.c_str(), "rb");
	if (!file)
		return values;
	char line[4096];
	while (std::fgets(line, sizeof(line), file))
	{
		std::string text = trim(line);
		if (text.empty() || text.front() == '#' || text.front() == ';' || text.front() == '[')
			continue;
		const auto separator = text.find('=');
		if (separator == std::string::npos)
			continue;
		std::string key = trim(text.substr(0, separator));
		if (!key.empty())
			values[key] = trim(text.substr(separator + 1));
	}
	std::fclose(file);
	return values;
}

std::string valueFor(const std::unordered_map<std::string, std::string>& values,
	                 const std::string& key)
{
	const auto iterator = values.find(key);
	return iterator == values.end() ? std::string{} : iterator->second;
}
} // namespace

std::string SmbRootPath(const std::string& id)
{
	const std::string deviceName = deviceNameForId(id);
	return deviceName.empty() ? std::string{} : deviceName + ":/";
}

std::string SmbBrowsePath(const SmbShare& share)
{
	std::string result = SmbRootPath(share.id);
	if (result.empty() || share.path.empty())
		return result;
	std::string path = share.path;
	std::replace(path.begin(), path.end(), '\\', '/');
	while (!path.empty() && path.front() == '/')
		path.erase(path.begin());
	while (!path.empty() && path.back() == '/')
		path.pop_back();
	return path.empty() ? result : result + path;
}

bool InitializeUsb(std::string* error)
{
	std::lock_guard<std::mutex> initLock(s_usbInitMutex);
	if (s_usbInitialized.load(std::memory_order_acquire)) return true;

	// Register before starting the libusbhsfs manager. Registering afterwards
	// misses the first populate event, so a drive already attached at boot is
	// never published until it is unplugged and reconnected.
	usbHsFsSetFileSystemMountFlags(UsbHsFsMountFlags_ReplayJournal | UsbHsFsMountFlags_ShowHiddenFiles);
	usbHsFsSetPopulateCallback(usbStatusChanged,nullptr);
	const Result result=usbHsFsInitialize(0);
	if (R_FAILED(result))
	{
		usbHsFsSetPopulateCallback(nullptr,nullptr);
		if (error) { char message[64]; std::snprintf(message,sizeof(message),"USB initialization failed (0x%08x)",result); *error=message; }
		return false;
	}

	// Device discovery continues on libusbhsfs' manager thread. The callback
	// publishes the first and all subsequent snapshots without blocking the UI.
	s_usbInitialized.store(true,std::memory_order_release);
	return true;
}

uint64_t UsbStatusGeneration()
{
	return s_usbGeneration.load(std::memory_order_acquire);
}

void SetUsbStatusCallback(UsbStatusCallback callback, void* userData)
{
	std::lock_guard<std::mutex> lock(s_usbCallbackMutex);
	s_usbCallback=callback;
	s_usbCallbackData=callback?userData:nullptr;
}

UsbSnapshot GetUsbSnapshot()
{
	UsbSnapshot snapshot;
	if (!s_usbInitialized.load(std::memory_order_acquire)) return snapshot;
	std::lock_guard<std::mutex> lock(s_usbMutex);
	snapshot.generation=s_usbGeneration.load(std::memory_order_acquire);
	for(const auto& device:s_usbDevices)
		if(device.name[0]) snapshot.locations.emplace_back(makeUsbLocation(device));
	return snapshot;
}

std::string ResolveUsbPath(const std::string& id)
{
	for(const auto& location:GetUsbSnapshot().locations)
		if(location.id==id) return location.path;
	return {};
}

bool SafelyEjectUsb(const std::string& id, std::string* error)
{
	UsbHsFsDevice target{}; bool found=false; { std::lock_guard<std::mutex> lock(s_usbMutex); for(const auto& device:s_usbDevices) if(usbVolumeId(device)==id||usbPhysicalId(device)==id){ target=device; found=true; break; } }
	if(!found){ if(error)*error="The USB drive is no longer connected"; return false; }
	if(!usbHsFsUnmountDevice(&target,true)){ if(error)*error="Could not safely eject the USB drive; close files using it and try again"; return false; }
	return true;
}

bool GetCachedSmbStat(const std::string& path, struct stat* output)
{
	if (!output) return false;
	std::lock_guard<std::mutex> mountsLock(s_mountMutex);
	for (const auto& mount : s_smbMounts)
	{
		if (!mount->device || path.rfind(mount->device->rootPath, 0) != 0) continue;
		char fixed[PATH_MAX]{};
		if (!fixPath(path.c_str(), fixed, sizeof(fixed))) return false;
		std::lock_guard<std::mutex> ioLock(mount->ioMutex);
		const auto found = mount->directoryMetadata.find(fixed);
		if (found == mount->directoryMetadata.end()) return false;
		*output = found->second;
		return true;
	}
	return false;
}

bool MountSmb(const SmbShare& share, std::string* error, const std::atomic_bool* cancel)
{
	if (!validId(share.id) || share.server.empty() || share.share.empty())
	{
		if (error)
			*error = "SMB share settings are incomplete";
		return false;
	}
	{ std::lock_guard<std::mutex> lock(s_mountMutex); for(const auto& mount:s_smbMounts) if(mount->config.id==share.id) return true; }
	if(cancel&&cancel->load(std::memory_order_relaxed)){ if(error)*error="Connection cancelled"; return false; }

	auto mount = std::make_shared<SmbMount>();
	mount->config = share;
	mount->state = SmbConnectionState::Connecting;
	mount->context = CreateSmbContext();
	if (!mount->context)
	{
		if (error)
			*error = "Could not create the SMB client";
		return false;
	}
	smb2_set_security_mode(mount->context, SMB2_NEGOTIATE_SIGNING_ENABLED);
	smb2_set_timeout(mount->context, 6);
	if (!share.user.empty())
		smb2_set_user(mount->context, share.user.c_str());
	if (!share.password.empty())
		smb2_set_password(mount->context, share.password.c_str());
	if (!share.domain.empty())
		smb2_set_domain(mount->context, share.domain.c_str());
	const int connected = smb2_connect_share(mount->context, share.server.c_str(),
	                                         share.share.c_str(),
	                                         share.user.empty() ? nullptr : share.user.c_str());
	if (connected < 0)
	{
		if (error)
		{
			const char* detail = smb2_get_error(mount->context);
			*error = detail && *detail ? detail : "Could not connect to the SMB share";
		}
		mount->state = SmbConnectionState::Failed;
		return false;
	}
	if(cancel&&cancel->load(std::memory_order_relaxed)){ if(error)*error="Connection cancelled"; return false; }
	mount->connected = true;
	mount->state = SmbConnectionState::Connected;
	// The extra connections log in on their own threads, so the mount is not held
	// up by them; until each is ready, reads simply use fewer connections.
	StartLanes(mount.get());

	std::lock_guard<std::mutex> lock(s_mountMutex);
	for(const auto& existing:s_smbMounts) if(existing->config.id==share.id) return true;
	auto device=std::make_unique<SmbDevice>();
	device->deviceName=deviceNameForId(share.id); device->rootPath=device->deviceName+":/"; device->mount=mount;
	device->devoptab.name=device->deviceName.c_str(); device->devoptab.structSize=sizeof(SmbFile);
	device->devoptab.open_r=smbOpen; device->devoptab.close_r=smbClose;
	device->devoptab.write_r=smbWrite; device->devoptab.read_r=smbRead;
	device->devoptab.seek_r=smbSeek; device->devoptab.fstat_r=smbFstat;
	device->devoptab.stat_r=smbStat; device->devoptab.unlink_r=smbUnlink;
	device->devoptab.rename_r=smbRename; device->devoptab.mkdir_r=smbMkdir;
	device->devoptab.dirStateSize=sizeof(SmbDir); device->devoptab.diropen_r=smbDirOpen;
	device->devoptab.dirreset_r=smbDirReset; device->devoptab.dirnext_r=smbDirNext;
	device->devoptab.dirclose_r=smbDirClose; device->devoptab.statvfs_r=smbStatvfs;
	device->devoptab.ftruncate_r=smbTruncate; device->devoptab.fsync_r=smbSync;
	device->devoptab.deviceData=device.get(); device->devoptab.rmdir_r=smbRmdir; device->devoptab.lstat_r=smbStat;
	mount->device=device.get();
	if (AddDevice(&device->devoptab) < 0)
	{
		if (error)
			*error = "No free filesystem slot is available for the SMB share";
		return false;
	}
	s_smbDevices.emplace_back(std::move(device));
	s_smbMounts.emplace_back(std::move(mount));
	return true;
}

bool UnmountSmb(const std::string& id)
{
	std::shared_ptr<SmbMount> removed;
	{
		std::lock_guard<std::mutex> lock(s_mountMutex);
		const auto iterator=std::find_if(s_smbMounts.begin(),s_smbMounts.end(),[&](const auto& mount){return mount->config.id==id;});
		if(iterator==s_smbMounts.end()) return true;
		(*iterator)->retired.store(true,std::memory_order_release);
		(*iterator)->state.store(SmbConnectionState::Disconnected,std::memory_order_release);
		if((*iterator)->device){ (*iterator)->device->mount.reset(); RemoveDevice((*iterator)->device->rootPath.c_str()); }
		removed=std::move(*iterator); s_smbMounts.erase(iterator);
	}
	std::lock_guard<std::mutex> ioLock(removed->ioMutex);
	// Under ioMutex, so no read is waiting on a lane while they stop.
	StopLanes(removed->lanes);
	removed->CloseParked(nullptr);
	if(removed->context){ if(removed->connected)smb2_disconnect_share(removed->context); DestroySmbContext(removed->context); removed->context=nullptr; removed->connected=false; }
	return true;
}

bool IsSmbMounted(const std::string& id)
{
	std::lock_guard<std::mutex> lock(s_mountMutex);
	return std::any_of(s_smbMounts.begin(), s_smbMounts.end(),
	                   [&](const auto& mount) { return mount->config.id == id; });
}

SmbConnectionState GetSmbConnectionState(const std::string& id)
{
	std::lock_guard<std::mutex> lock(s_mountMutex); for(const auto& mount:s_smbMounts) if(mount->config.id==id) return mount->state.load(std::memory_order_acquire); return SmbConnectionState::Disconnected;
}

bool ReconnectSmb(const std::string& id, std::string* error, const std::atomic_bool* cancel)
{
	SmbShare config; { std::lock_guard<std::mutex> lock(s_mountMutex); const auto it=std::find_if(s_smbMounts.begin(),s_smbMounts.end(),[&](const auto& mount){return mount->config.id==id;}); if(it==s_smbMounts.end()){if(error)*error="SMB share is not registered";return false;} config=(*it)->config; }
	UnmountSmb(id); return MountSmb(config,error,cancel);
}

std::vector<Location> ListUsbLocations()
{
	return GetUsbSnapshot().locations;
}

std::vector<SmbShare> LoadSmbShares(const std::string& iniPath)
{
	const auto values = readIni(iniPath);
	const std::string countText = valueFor(values, "Storage/SmbCount");
	const int count = std::clamp(std::atoi(countText.c_str()), 0, 8);
	std::vector<SmbShare> shares;
	shares.reserve(count);
	for (int index = 0; index < count; ++index)
	{
		const std::string prefix = "Storage/Smb" + std::to_string(index);
		SmbShare share;
		share.id = valueFor(values, prefix + "Id");
		share.name = valueFor(values, prefix + "Name");
		share.server = valueFor(values, prefix + "Server");
		share.share = valueFor(values, prefix + "Share");
		share.path = valueFor(values, prefix + "Path");
		share.user = valueFor(values, prefix + "User");
		share.password = valueFor(values, prefix + "Password");
		share.domain = valueFor(values, prefix + "Domain");
		const std::string automatic = valueFor(values, prefix + "AutoMount");
		share.autoMount = automatic.empty() || automatic == "1" || automatic == "true";
		if (validId(share.id) && !share.server.empty() && !share.share.empty())
			shares.emplace_back(std::move(share));
	}
	return shares;
}

void InitializeFromConfig(const std::string& iniPath, bool initializeUsb,
                           std::vector<std::string>* errors,
                           const std::string& requiredPath)
{
	std::string error;
	if (initializeUsb && !InitializeUsb(&error) && errors)
		errors->emplace_back(std::move(error));
	{
		const auto values = readIni(iniPath);
		// Storage/SmbConnections: total connections per share (1 = no lanes).
		const std::string text = valueFor(values, "Storage/SmbConnections");
		const int connections = text.empty() ? kSmbDefaultConnections
		                                     : std::clamp(std::atoi(text.c_str()), 1, kSmbMaxConnections);
		s_smbConnections.store(connections);
		// Storage/SmbBlockCacheMB: shared block cache per share, 0 = off, max 512.
		const std::string cacheText = valueFor(values, "Storage/SmbBlockCacheMB");
		const int cacheMB = cacheText.empty() ? static_cast<int>(kSmbDefaultBlockCacheMB)
		                                      : std::clamp(std::atoi(cacheText.c_str()), 0, 512);
		s_smbBlockCacheBytes.store(static_cast<size_t>(cacheMB) * 1024 * 1024);
		// Storage/SmbStartupCacheMB: startup cache per game on the SD card, 0 = off,
		// max 512. Never in the launcher, whatever the ini says.
		const std::string startupText = valueFor(values, "Storage/SmbStartupCacheMB");
		const int startupMB = SWITCHSTORAGE_IN_LAUNCHER ? 0
		                    : startupText.empty() ? static_cast<int>(kSmbDefaultStartupCacheMB)
		                                          : std::clamp(std::atoi(startupText.c_str()), 0, 512);
		s_smbStartupCacheBytes.store(static_cast<size_t>(startupMB) * 1024 * 1024);
	}
	for (const auto& share : LoadSmbShares(iniPath))
	{
		const std::string root = SmbRootPath(share.id);
		const bool required = !requiredPath.empty() && !root.empty() &&
			requiredPath.compare(0, root.size(), root) == 0;
		if (!share.autoMount && !required)
			continue;
		error.clear();
		if (MountSmb(share, &error))
			continue;
		const std::string name = share.name.empty() ? share.share : share.name;
		cemuLog_log(LogType::Force, "SMB: could not mount \"{}\": {}", name, error);
		if (errors)
			errors->emplace_back(name + ": " + error);
	}
}

void Shutdown()
{
	s_smbQuickShutdown.store(true, std::memory_order_release);
	SetUsbStatusCallback(nullptr,nullptr);
	// SD card only, no network: finishes a recording cut short by the exit.
	StopSdRecording();
	std::vector<std::shared_ptr<SmbMount>> mounts;
	{
		std::lock_guard<std::mutex> lock(s_mountMutex);
		for(auto& mount:s_smbMounts){
			mount->retired.store(true,std::memory_order_release);
			mount->state.store(SmbConnectionState::Disconnected,std::memory_order_release);
			if(mount->device){mount->device->mount.reset();RemoveDevice(mount->device->rootPath.c_str());}
		}
		mounts.swap(s_smbMounts);
	}
	for(const auto& mount:mounts){
		std::lock_guard<std::mutex> ioLock(mount->ioMutex);
		StopLanes(mount->lanes);
		mount->CloseParked(nullptr);
		// No smb2_disconnect_share here: see s_smbQuickShutdown.
		if(mount->context){DestroySmbContext(mount->context);mount->context=nullptr;mount->connected=false;}
	}
	if (s_usbInitialized)
	{
		usbHsFsSetPopulateCallback(nullptr, nullptr);
		usbHsFsExit();
		s_usbInitialized = false;
	}
}
} // namespace SwitchStorage
