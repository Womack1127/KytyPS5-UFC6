/* KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
   Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

   Tells UFC 6 by the code in its eboot.bin, for copies of the game without a readable sce_sys/param.json (GitHub #13,
   #14, #36, #38). Plain C, used by the engine (loader/systemContent.cpp) and by the launcher (ufc6/launcher/launch.c). */
#ifndef KYTY_COMMON_UFC6CODE_H_
#define KYTY_COMMON_UFC6CODE_H_

#include <stdint.h>
#include <string.h>

/* Reads `size` bytes at `offset` of eboot.bin: 1 = all of them, 0 = not. */
typedef int (*Ufc6ReadFn)(void* file, uint64_t offset, void* out, uint32_t size);

typedef struct Ufc6Eboot {
	Ufc6ReadFn read;
	void*      file;
	uint64_t   elf;      /* where the ELF header is: 0, or behind the SELF header and its table */
	uint64_t   phoff;
	uint16_t   phnum;
	uint16_t   segments; /* of the SELF, 0 = a plain ELF */
} Ufc6Eboot;

static inline uint64_t Ufc6Get(const uint8_t* p, int bytes) { /* little endian */
	uint64_t v = 0;
	while (bytes-- > 0) {
		v = v << 8 | p[bytes];
	}
	return v;
}

static inline int Ufc6Open(Ufc6Eboot* e, Ufc6ReadFn read, void* file) {
	uint8_t h[64];
	memset(e, 0, sizeof(*e));
	e->read = read;
	e->file = file;
	if (!read(file, 0, h, 32)) {
		return 0;
	}
	if (Ufc6Get(h, 4) == 0x1D3D154Fu || Ufc6Get(h, 4) == 0xEEF51454u) {
		e->segments = (uint16_t)Ufc6Get(h + 24, 2);
		e->elf      = 32u + 32u * (uint64_t)e->segments;
	}
	if (!read(file, e->elf, h, 64) || Ufc6Get(h, 4) != 0x464C457Fu || Ufc6Get(h + 54, 2) != 56) {
		return 0;
	}
	e->phoff = e->elf + Ufc6Get(h + 32, 8);
	e->phnum = (uint16_t)Ufc6Get(h + 56, 2);
	return e->phnum != 0 && e->phnum <= 64 && e->segments <= 128;
}

/* Reads `size` bytes of the program at address `va`, as the engine loads them (Loader::Elf64::LoadSegment). */
static inline int Ufc6ReadAt(const Ufc6Eboot* e, uint64_t va, void* out, uint32_t size) {
	uint16_t i, k;
	for (i = 0; i < e->phnum; i++) {
		uint8_t  p[56], s[32];
		uint64_t offset, start, length;
		if (!e->read(e->file, e->phoff + 56u * (uint64_t)i, p, 56)) {
			return 0;
		}
		offset = Ufc6Get(p + 8, 8);
		start  = Ufc6Get(p + 16, 8);
		length = Ufc6Get(p + 32, 8);
		if (Ufc6Get(p, 4) != 1 /* PT_LOAD */ || va < start || va - start > length || length - (va - start) < size) {
			continue;
		}
		if (e->segments == 0) {
			return e->read(e->file, offset + (va - start), out, size);
		}
		for (k = 0; k < e->segments; k++) {
			uint64_t type;
			if (!e->read(e->file, 32u + 32u * (uint64_t)k, s, 32)) {
				return 0;
			}
			type = Ufc6Get(s, 8);
			if ((type & 0x800u) != 0 && (type >> 20 & 0xFFFu) == i) {
				/* packed or encrypted: nothing to read here */
				return Ufc6Get(s + 16, 8) == Ufc6Get(s + 24, 8) && e->read(e->file, Ufc6Get(s + 8, 8) + (va - start), out, size);
			}
		}
		return 0;
	}
	return 0;
}

/* The version of UFC 6 that this eboot.bin is, NULL = not UFC 6 (or not readable). 01.005 and 01.006 have the same
   code: both are "01.006.000". */
static inline const char* Ufc6VersionFromCode(Ufc6ReadFn read, void* file) {
	/* The game clock, at the same place in every version so far; a copy with a speed mod in it jumps out of there. */
	static const uint8_t CLOCK1[19] = {0x48, 0x8B, 0x43, 0x20, 0x4D, 0x89, 0xEC, 0x4C, 0x2B, 0x63,
	                                   0x38, 0x48, 0x8D, 0x7D, 0xC8, 0x48, 0x89, 0x45, 0xC8};
	static const uint8_t CLOCK2[4] = {0x48, 0x8B, 0x43, 0x20}, CLOCK2_MOD[4] = {0x48, 0x8B, 0x45, 0xC0};
	static const uint8_t CLOCK3[6] = {0xC4, 0xC1, 0x7A, 0x10, 0x47, 0x04};
	/* 01.005 and 01.006 only (01.004 has them elsewhere): the output size (3840, any width, 2160), and the controller
	   interval behind the instruction that "Faster controller reading" changes */
	static const uint8_t WIDTH[5] = {0xBA, 0x00, 0x0F, 0x00, 0x00}, HEIGHT[5] = {0xBE, 0x70, 0x08, 0x00, 0x00};
	static const uint8_t POLL[14] = {0x4C, 0x89, 0xF7, 0xC4, 0xE1, 0xFB, 0x2A, 0xC0, 0xC5, 0xFB, 0x59, 0x05, 0x49, 0x3B};
	uint8_t   a[19], b[4], c[6], d[15], p[14];
	Ufc6Eboot e;
	int       newer;
	if (!Ufc6Open(&e, read, file) || !Ufc6ReadAt(&e, 0x35156, a, 19) || !Ufc6ReadAt(&e, 0x3517B, b, 4) ||
	    !Ufc6ReadAt(&e, 0x3538F, c, 6)) {
		return 0;
	}
	newer = Ufc6ReadAt(&e, 0x3B46914, d, 15) && memcmp(d, WIDTH, 5) == 0 && d[5] == 0xB9 && memcmp(d + 10, HEIGHT, 5) == 0 &&
	        Ufc6ReadAt(&e, 0x2FB2E57, p, 14) && memcmp(p, POLL, 14) == 0;
	if (newer || (memcmp(a, CLOCK1, 19) == 0 && memcmp(b, CLOCK2, 4) == 0 && memcmp(c, CLOCK3, 6) == 0) ||
	    (a[0] == 0xE9 && memcmp(b, CLOCK2_MOD, 4) == 0 && c[0] == 0xE9)) {
		return newer ? "01.006.000" : "01.004.000";
	}
	return 0;
}

#endif /* KYTY_COMMON_UFC6CODE_H_ */
