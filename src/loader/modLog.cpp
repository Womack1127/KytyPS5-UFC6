// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "loader/modLog.h"

#include "common/abi.h"
#include "common/assert.h"
#include "common/virtualMemory.h"
#include "kernel/memory.h"
#include "loader/modLogStub.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef min
#undef max
#endif

namespace Loader::ModLog {

namespace {

enum class Mode { Every, Once, RespOpen, RespSet, RespSend };

struct Installed {
	Hook hook;
	Mode mode = Mode::Every;
};

struct Pending {
	uint64_t* slot;
	uint64_t  ret;
	uint32_t  id;
};

struct Response {
	uint64_t    caller = 0;
	std::string items;
	int         count = 0;
};

struct ThreadState {
	std::vector<Pending>                   pending; // logged returns still to come; its size is the depth
	std::vector<Response>                  responses;
	std::unordered_map<uint64_t, uint32_t> once;
};

constexpr uint64_t kMaxFileBytes    = 500ull << 20;
constexpr size_t   kMaxPending      = 256;
constexpr size_t   kMaxResponses    = 8;
constexpr int      kMaxResponseKeys = 512;
constexpr size_t   kMaxOnce         = 1u << 18; // per thread
constexpr size_t   kMaxTables       = 4096;

std::vector<Installed> g_hooks;
uint64_t               g_thunk  = 0;
uint64_t               g_delta  = 0; // loaded address - cheat-file address
uint64_t               g_begin  = 0;
uint64_t               g_end    = 0;
std::atomic<bool>      g_running {false};
std::atomic<bool>      g_paused {false};
std::mutex             g_mutex; // guards everything below
std::string            g_buffer;
std::unordered_set<uint64_t> g_tables;
FILE*                  g_file    = nullptr;
uint64_t               g_written = 0;
const auto             g_start   = std::chrono::steady_clock::now();

ThreadState* State() {
	// A plain pointer: guest threads start without running any thread_local constructors.
	static thread_local ThreadState* state = nullptr;
	if (state == nullptr) {
		state = new ThreadState;
	}
	return state;
}

long long Millis() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
	                                                             g_start)
	    .count();
}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
bool ReadGuest(uint64_t address, void* out, size_t size) {
	SIZE_T done = 0;
	return address >= 0x10000 &&
	       ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), out, size,
	                         &done) != 0 &&
	       done == size;
}
unsigned long ThreadId() {
	return GetCurrentThreadId();
}
#else
bool ReadGuest(uint64_t /*address*/, void* /*out*/, size_t /*size*/) {
	return false;
}
unsigned long ThreadId() {
	return 0;
}
#endif

void Hex(uint64_t value, std::string* out) {
	char text[24];
	std::snprintf(text, sizeof(text), "\"0x%llX\"", static_cast<unsigned long long>(value));
	*out += text;
}

void Bytes(const uint8_t* bytes, size_t size, std::string* out) {
	static const char* digits = "0123456789ABCDEF";
	*out += '"';
	for (size_t i = 0; i < size; i++) {
		*out += digits[bytes[i] >> 4];
		*out += digits[bytes[i] & 15];
	}
	*out += '"';
}

void Json(const std::string& text, std::string* out) {
	*out += '"';
	for (const char ch: text) {
		const auto c = static_cast<unsigned char>(ch);
		if (c == '"' || c == '\\') {
			*out += '\\';
			*out += ch;
		} else if (c < 0x20 || c >= 0x7F) {
			char escaped[8];
			std::snprintf(escaped, sizeof(escaped), "\\u%04X", c);
			*out += escaped;
		} else {
			*out += ch;
		}
	}
	*out += '"';
}

// A NUL-terminated run of printable ASCII (tabs and newlines allowed), cut at 256 characters.
bool ReadString(uint64_t address, std::string* text) {
	char   buffer[256];
	size_t got = 0;
	while (got < sizeof(buffer)) {
		const size_t chunk =
		    std::min<size_t>(sizeof(buffer) - got, 0x1000 - ((address + got) & 0xFFF));
		if (!ReadGuest(address + got, buffer + got, chunk)) {
			break;
		}
		got += chunk;
	}
	size_t length = 0;
	for (; length < got && buffer[length] != 0; length++) {
		const auto c = static_cast<unsigned char>(buffer[length]);
		if ((c < 0x20 && c != '\t' && c != '\n') || c >= 0x7F) {
			return false;
		}
	}
	if (length == 0 || (length == got && got < sizeof(buffer))) {
		return false; // empty, or unreadable memory before the end
	}
	text->assign(buffer, length);
	return true;
}

void Emit(const std::string& line) {
	std::lock_guard<std::mutex> lock(g_mutex);
	g_buffer += line;
	g_buffer += '\n';
}

// {"x":"0x...","b":"<size bytes>"}; the bytes only if all of them are readable.
void Pointer(uint64_t value, size_t size, std::string* out) {
	uint8_t bytes[0x100];
	*out += "{\"x\":";
	Hex(value, out);
	if (size != 0 && size <= sizeof(bytes) && ReadGuest(value, bytes, size)) {
		*out += ",\"b\":";
		Bytes(bytes, size, out);
	}
	*out += '}';
}

void Table(uint64_t value, std::string* out) {
	Hex(value, out);
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		if (g_tables.size() >= kMaxTables || !g_tables.insert(value).second) {
			return;
		}
	}
	std::string line = "{\"table\":";
	Pointer(value, 0x100, &line);
	line += '}';
	Emit(line);
}

void Arg(char type, uint64_t value, std::string* out) {
	std::string text;
	switch (type) {
		case 'i': *out += std::to_string(static_cast<int32_t>(value)); return;
		case 'q': *out += std::to_string(static_cast<int64_t>(value)); return;
		case 's':
			if (ReadString(value, &text)) {
				Json(text, out);
			} else {
				Hex(value, out);
			}
			return;
		case 'S':
			if (ReadString(value, &text)) {
				Json(text, out);
			} else {
				Pointer(value, 0x10, out);
			}
			return;
		case 'p': Pointer(value, 0x40, out); return;
		case 't': Table(value, out); return;
		default: *out += "null"; return;
	}
}

void Args(const Installed& hook, const uint64_t* regs, std::string* out) {
	*out += '[';
	for (size_t i = 0; i < hook.hook.args.size() && i < 6; i++) {
		if (i != 0) {
			*out += ',';
		}
		Arg(hook.hook.args[i], regs[i], out);
	}
	*out += ']';
}

void Caller(uint64_t address, std::string* out) {
	if (address >= g_begin && address < g_end) {
		Hex(address - g_delta, out);
	} else {
		*out += "\"host:";
		out->append(std::to_string(address));
		*out += '"';
	}
}

void Head(const char* name, size_t depth, std::string* line) {
	*line += "{\"t\":";
	*line += std::to_string(Millis());
	*line += ",\"th\":";
	*line += std::to_string(ThreadId());
	*line += ",\"d\":";
	*line += std::to_string(depth);
	*line += ",\"h\":";
	Json(name, line);
}

// Counts calls with the same hook, caller and raw arguments (pointers left out: objects differ per
// call); true on the 1st, 10th, 100th... call.
bool Once(ThreadState* state, uint32_t id, uint64_t caller, const Installed& hook,
          const uint64_t* regs, uint32_t* count) {
	uint64_t hash = 1469598103934665603ull;
	auto     mix  = [&hash](uint64_t value) {
        hash = (hash ^ value) * 1099511628211ull;
	};
	mix(id);
	mix(caller);
	for (size_t i = 0; i < hook.hook.args.size() && i < 6; i++) {
		if (hook.hook.args[i] != 'p') {
			mix(regs[i]);
		}
	}
	auto found = state->once.find(hash);
	if (found == state->once.end()) {
		if (state->once.size() >= kMaxOnce) {
			return false;
		}
		found = state->once.emplace(hash, 0).first;
	}
	*count = ++found->second;
	for (uint32_t power = 1; power != 0 && power <= *count; power *= 10) {
		if (power == *count) {
			return true;
		}
		if (power > 100000000) {
			break;
		}
	}
	return false;
}

void EmitResponse(ThreadState* state, uint64_t send_caller) {
	const Response& response = state->responses.back();
	std::string     line;
	Head("response", state->pending.size(), &line);
	line += ",\"handler\":";
	Caller(response.caller, &line);
	line += ",\"send\":";
	if (send_caller != 0) {
		Caller(send_caller, &line);
	} else {
		line += "null";
	}
	line += ",\"kv\":[";
	line += response.items;
	line += "]}";
	Emit(line);
	state->responses.pop_back();
}

KYTY_SYSV_ABI void Enter(Stub::EntryFrame* frame) {
	if (!g_running.load(std::memory_order_relaxed) || g_paused.load(std::memory_order_relaxed) ||
	    frame->id >= g_hooks.size()) {
		return;
	}
	const auto     id     = static_cast<uint32_t>(frame->id);
	const auto&    hook   = g_hooks[id];
	auto*          state  = State();
	const uint64_t regs[] = {frame->rdi, frame->rsi, frame->rdx, frame->rcx, frame->r8, frame->r9};
	uint32_t       count  = 0;

	switch (hook.mode) {
		case Mode::RespOpen:
			if (state->responses.size() >= kMaxResponses) {
				EmitResponse(state, 0);
			}
			state->responses.push_back({frame->ret, {}, 0});
			return;
		case Mode::RespSet:
			if (!state->responses.empty()) {
				auto& response = state->responses.back();
				if (response.count++ < kMaxResponseKeys) {
					if (!response.items.empty()) {
						response.items += ',';
					}
					Args(hook, regs, &response.items);
				}
				return;
			}
			if (!Once(state, id, frame->ret, hook, regs, &count)) {
				return;
			}
			break;
		case Mode::RespSend:
			if (!state->responses.empty()) {
				EmitResponse(state, frame->ret);
				return;
			}
			break;
		case Mode::Once:
			if (!Once(state, id, frame->ret, hook, regs, &count)) {
				return;
			}
			break;
		case Mode::Every: break;
	}

	std::string line;
	Head(hook.hook.name.c_str(), state->pending.size(), &line);
	line += ",\"c\":";
	Caller(frame->ret, &line);
	if (count != 0) {
		line += ",\"n\":";
		line += std::to_string(count);
	}
	line += ",\"a\":";
	Args(hook, regs, &line);
	line += '}';
	Emit(line);

	if (hook.hook.ret && state->pending.size() < kMaxPending) {
		state->pending.push_back({&frame->ret, frame->ret, id});
		frame->ret = g_thunk;
	}
}

KYTY_SYSV_ABI void Leave(Stub::LeaveFrame* frame) {
	auto*      state   = State();
	auto&      pending = state->pending;
	uint64_t*  slot    = &frame->ret;
	for (size_t i = pending.size(); i-- > 0;) {
		if (pending[i].slot != slot) {
			continue;
		}
		const Pending found = pending[i];
		// Entries pushed after this one, deeper on this same stack, belong to frames unwound without
		// returning; entries on other stacks (fibers) stay.
		pending.erase(std::remove_if(pending.begin() + static_cast<ptrdiff_t>(i) + 1, pending.end(),
		                             [slot](const Pending& entry) {
			                             return entry.slot < slot && slot - entry.slot < (1 << 17);
		                             }),
		              pending.end());
		pending.erase(pending.begin() + static_cast<ptrdiff_t>(i));
		frame->ret = found.ret;

		if (g_running.load(std::memory_order_relaxed) && !g_paused.load(std::memory_order_relaxed)) {
			std::string line;
			Head(g_hooks[found.id].hook.name.c_str(), pending.size(), &line);
			line += ",\"r\":";
			Hex(frame->rax, &line);
			line += ",\"ri\":";
			line += std::to_string(static_cast<int32_t>(frame->rax));
			line += '}';
			Emit(line);
		}
		return;
	}
	EXIT("ModLog: a hooked function returned, but its return address is lost\n");
}

void WriteBuffer() {
	std::string out;
	std::lock_guard<std::mutex> lock(g_mutex);
	out.swap(g_buffer);
	if (g_file == nullptr || out.empty()) {
		return;
	}
	if (g_written + out.size() > kMaxFileBytes) {
		const char* full = "{\"full\":true}\n";
		std::fwrite(full, 1, std::strlen(full), g_file);
		std::fclose(g_file);
		g_file = nullptr;
		g_running = false;
		::printf("ModLog: log file is full, logging stopped\n");
		return;
	}
	std::fwrite(out.data(), 1, out.size(), g_file);
	std::fflush(g_file);
	g_written += out.size();
}

// Flushes the buffer every second; F5 writes a marker line, F6 pauses and resumes.
void Writer() {
	bool       f5_down = false;
	bool       f6_down = false;
	int        marker  = 0;
	long long  flushed = Millis();
	for (;;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		const bool f5 = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
		const bool f6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
		if (f5 && !f5_down) {
			marker++;
			Emit("{\"t\":" + std::to_string(Millis()) + ",\"marker\":" + std::to_string(marker) +
			     "}");
			::printf("ModLog: marker %d\n", marker);
		}
		if (f6 && !f6_down) {
			const bool paused = !g_paused.load();
			g_paused          = paused;
			Emit("{\"t\":" + std::to_string(Millis()) + ",\"paused\":" + (paused ? "true" : "false") +
			     "}");
			::printf("ModLog: %s\n", paused ? "paused" : "logging");
		}
		f5_down = f5;
		f6_down = f6;
#endif
		if (Millis() - flushed >= 1000) {
			WriteBuffer();
			flushed = Millis();
		}
	}
}

FILE* OpenLog(const std::string& log_file, std::string* path_out) {
	std::filesystem::path path(log_file);
	const auto            now = std::time(nullptr);
	std::tm               local {};
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	localtime_s(&local, &now);
#else
	localtime_r(&now, &local);
#endif
	char stamp[32];
	std::strftime(stamp, sizeof(stamp), "-%Y%m%d-%H%M%S", &local);
	path.replace_filename(path.stem().string() + stamp + path.extension().string());
	std::error_code ignored;
	std::filesystem::create_directories(path.parent_path(), ignored);
	*path_out = path.string();
	return std::fopen(path_out->c_str(), "wb");
}

} // namespace

bool Install(std::vector<Hook> hooks, const std::string& log_file, uint64_t module_begin,
             uint64_t module_end, std::string* error) {
#if KYTY_PLATFORM != KYTY_PLATFORM_WINDOWS
	*error = "log hooks are only built for Windows";
	return false;
#else
	if (hooks.empty()) {
		return true;
	}
	if (!g_hooks.empty()) {
		*error = "log hooks are already installed";
		return false;
	}

	size_t size = Stub::Thunk(0).size() + 16;
	for (const auto& hook: hooks) {
		size += Stub::Entry(0, 0, hook.moved, 0).size() + 16;
	}
	size                = (size + 0x3FFF) & ~static_cast<size_t>(0x3FFF);
	const uint64_t search = (module_end + 0x3FFF) & ~0x3FFFull;
	const uint64_t memory = Libs::LibKernel::Memory::AllocateRuntimeMemory(
	    search, size, Common::VirtualMemory::Mode::ExecuteReadWrite, "game_cheat_log_stubs");
	if (memory == 0) {
		*error = "could not allocate log stub memory";
		return false;
	}

	std::string path;
	g_file = OpenLog(log_file, &path);
	if (g_file == nullptr) {
		Libs::LibKernel::Memory::FreeGuestMemory(memory, size);
		*error = "could not create log file " + path;
		return false;
	}

	g_begin = module_begin;
	g_end   = module_end;
	g_delta = hooks.front().target_address - hooks.front().source_address;
	for (auto& hook: hooks) {
		Installed installed;
		installed.mode = hook.mode == "once"        ? Mode::Once
		                 : hook.mode == "resp_open" ? Mode::RespOpen
		                 : hook.mode == "resp_set"  ? Mode::RespSet
		                 : hook.mode == "resp_send" ? Mode::RespSend
		                                            : Mode::Every;
		installed.hook = std::move(hook);
		g_hooks.push_back(std::move(installed));
	}

	uint64_t at  = memory;
	auto     put = [&at](const std::vector<uint8_t>& code) {
        const uint64_t start = at;
        std::memcpy(reinterpret_cast<void*>(start), code.data(), code.size());
        (void)Common::VirtualMemory::FlushInstructionCache(start, code.size());
        at += (code.size() + 15) & ~static_cast<size_t>(15);
        return start;
	};
	g_thunk = put(Stub::Thunk(reinterpret_cast<uint64_t>(&Leave)));

	int hooked = 0;
	for (uint32_t id = 0; id < g_hooks.size(); id++) {
		const auto& hook   = g_hooks[id].hook;
		auto*       target = reinterpret_cast<uint8_t*>(hook.target_address);
		if (std::memcmp(target, hook.moved.data(), hook.moved.size()) != 0) {
			::printf("ModLog: skipped %s: its bytes were changed by another cheat\n",
			         hook.name.c_str());
			continue;
		}
		const uint64_t stub = put(Stub::Entry(id, reinterpret_cast<uint64_t>(&Enter), hook.moved,
		                                      hook.target_address + hook.moved.size()));
		const auto     jump = Stub::Jump(hook.target_address, stub, hook.moved.size());
		if (jump.empty()) {
			::printf("ModLog: skipped %s: its stub is out of jump range\n", hook.name.c_str());
			continue;
		}
		std::memcpy(target, jump.data(), jump.size());
		(void)Common::VirtualMemory::FlushInstructionCache(hook.target_address, jump.size());
		hooked++;
	}

	g_running = true;
	std::thread(Writer).detach();
	::printf("ModLog: %d of %zu hooks installed, log %s (F5 marker, F6 pause)\n", hooked,
	         g_hooks.size(), path.c_str());
	return true;
#endif
}

void Flush() {
	if (!g_hooks.empty()) {
		WriteBuffer();
	}
}

} // namespace Loader::ModLog
