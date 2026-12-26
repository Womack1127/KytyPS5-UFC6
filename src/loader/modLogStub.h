// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_LOADER_MOD_LOG_STUB_H_
#define KYTY_LOADER_MOD_LOG_STUB_H_

// Machine code for the cheat-file log hooks (see modLog.h). Kept free of other emulator headers so
// a standalone test can run the same bytes.

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace Loader::ModLog::Stub {

// What the entry stub hands the logger: the registers it saved, lowest address first. "ret" is the
// hooked function's own return-address slot: the logger may point it at the return thunk.
struct EntryFrame {
	uint64_t r11, r10, r9, r8, rdi, rsi, rdx, rcx, rax, id, ret;
};
// What the return thunk hands the logger: the return values and the slot the thunk returns through,
// which is the same stack address as EntryFrame::ret was. The logger writes the real address there.
struct LeaveFrame {
	uint64_t rax, rdx, ret;
};

struct Code {
	std::vector<uint8_t> bytes;
	void Put(std::initializer_list<uint8_t> list) { bytes.insert(bytes.end(), list); }
	void Put(const std::vector<uint8_t>& list) { bytes.insert(bytes.end(), list.begin(), list.end()); }
	void Put32(uint32_t value) {
		for (int i = 0; i < 4; i++) {
			bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
		}
	}
	void Put64(uint64_t value) {
		for (int i = 0; i < 8; i++) {
			bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
		}
	}
	// movdqu [rsp+16*k], xmmk (store) or the reverse (load), for k < count.
	void Xmm(int count, bool store) {
		for (int k = 0; k < count; k++) {
			Put({0xF3, 0x0F, static_cast<uint8_t>(store ? 0x7F : 0x6F),
			     static_cast<uint8_t>(0x44 | (k << 3)), 0x24, static_cast<uint8_t>(k * 16)});
		}
	}
};

// Entry stub for one hook: saves the argument registers and calls enter(EntryFrame*) with the SysV
// ABI, restores them, runs the moved bytes, then jumps back into the function after them.
inline std::vector<uint8_t> Entry(uint32_t id, uint64_t enter, const std::vector<uint8_t>& moved,
                                  uint64_t resume) {
	Code c;
	c.Put({0x68});
	c.Put32(id); // push id
	c.Put({0x50, 0x51, 0x52, 0x56, 0x57});             // push rax, rcx, rdx, rsi, rdi
	c.Put({0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53}); // push r8, r9, r10, r11
	c.Put({0x55, 0x48, 0x89, 0xE5});                   // push rbp; mov rbp, rsp
	c.Put({0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00}); // sub rsp, 0x80
	c.Put({0x48, 0x83, 0xE4, 0xF0});                   // and rsp, -16
	c.Xmm(8, true);
	c.Put({0x48, 0x8D, 0x7D, 0x08}); // lea rdi, [rbp+8] (EntryFrame)
	c.Put({0x48, 0xB8});
	c.Put64(enter);          // mov rax, enter
	c.Put({0xFF, 0xD0});     // call rax
	c.Xmm(8, false);
	c.Put({0x48, 0x89, 0xEC, 0x5D});                   // mov rsp, rbp; pop rbp
	c.Put({0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58}); // pop r11, r10, r9, r8
	c.Put({0x5F, 0x5E, 0x5A, 0x59, 0x58});             // pop rdi, rsi, rdx, rcx, rax
	c.Put({0x48, 0x8D, 0x64, 0x24, 0x08});             // lea rsp, [rsp+8] (drop id)
	c.Put(moved);
	c.Put({0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
	c.Put64(resume); // jmp [rip+0]
	return c.bytes;
}

// Shared return thunk: a hooked function with a logged return comes back here instead of to its
// caller. It calls leave(LeaveFrame*), which logs the return value and stores the real return
// address in the slot, then returns through it with rax, rdx, xmm0 and xmm1 intact.
inline std::vector<uint8_t> Thunk(uint64_t leave) {
	Code c;
	c.Put({0x48, 0x83, 0xEC, 0x08});       // sub rsp, 8 (the slot, at the old return-address address)
	c.Put({0x52, 0x50});                   // push rdx, rax
	c.Put({0x55, 0x48, 0x89, 0xE5});       // push rbp; mov rbp, rsp
	c.Put({0x48, 0x83, 0xEC, 0x20});       // sub rsp, 0x20
	c.Put({0x48, 0x83, 0xE4, 0xF0});       // and rsp, -16
	c.Xmm(2, true);
	c.Put({0x48, 0x8D, 0x7D, 0x08}); // lea rdi, [rbp+8] (LeaveFrame)
	c.Put({0x48, 0xB8});
	c.Put64(leave);      // mov rax, leave
	c.Put({0xFF, 0xD0}); // call rax
	c.Xmm(2, false);
	c.Put({0x48, 0x89, 0xEC, 0x5D}); // mov rsp, rbp; pop rbp
	c.Put({0x58, 0x5A, 0xC3});       // pop rax, rdx; ret
	return c.bytes;
}

// What replaces the first bytes of a hooked function: jmp rel32 to its stub, the rest int3 (nothing
// may jump into the moved bytes). Empty if the stub is out of rel32 reach.
inline std::vector<uint8_t> Jump(uint64_t from, uint64_t to, size_t size) {
	const auto distance = static_cast<int64_t>(to - (from + 5));
	if (size < 5 || distance < INT32_MIN || distance > INT32_MAX) {
		return {};
	}
	Code c;
	c.Put({0xE9});
	c.Put32(static_cast<uint32_t>(distance));
	c.bytes.resize(size, 0xCC);
	return c.bytes;
}

} // namespace Loader::ModLog::Stub

#endif // KYTY_LOADER_MOD_LOG_STUB_H_
