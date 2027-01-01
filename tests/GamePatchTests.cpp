// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The cheat file on a made-up copy of another game version: code moved, call targets and data moved by other
// amounts, some edits' bytes there more than once. Only the edits' own bytes are real (UFC 6 01.006); the rest is noise.
#include "common/file.h"
#include "common/ufc6Code.h"
#include "loader/gamePatch.cpp" // NOLINT(bugprone-suspicious-include): its helpers are file-local
#include "loader/symbolDatabase.h"

#include <functional>
#include <map>
#include <random>

namespace Loader {

ThreadLocalStorage::~ThreadLocalStorage() = default;
Program::Program()              = default;
Program::~Program()             = default;

bool SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::strcmp(name, "TITLE_ID") == 0 ? "PPSA23566" : "01.004.000";
	return true;
}

namespace ModLog {
bool Install(std::vector<Hook> /*hooks*/, const std::string& /*file*/, uint64_t /*begin*/, uint64_t /*end*/,
             std::string* /*error*/) {
	return true;
}
void Flush() {}
} // namespace ModLog

} // namespace Loader

namespace Libs::LibKernel::Memory {
// The made-up game has room for this behind its end.
uint64_t AllocateRuntimeMemory(uint64_t address, uint64_t /*size*/, Common::VirtualMemory::Mode /*mode*/,
                               const char* /*name*/, bool /*fixed*/) {
	return address;
}
bool FreeGuestMemory(uint64_t /*address*/, uint64_t /*size*/) { return true; }
} // namespace Libs::LibKernel::Memory

namespace {

int g_failed = 0;

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("FAILED line %d: %s\n", __LINE__, #x);                                                         \
			g_failed++;                                                                                                \
		}                                                                                                              \
	} while (false)

using Bytes = std::vector<uint8_t>;

Bytes Hex(const std::string& text) {
	Bytes out;
	for (size_t i = 0; i + 1 < text.size(); i += 2) {
		out.push_back(static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
	}
	return out;
}

struct Row {
	std::string name;
	uint64_t    address;
	std::string off;
	std::string on;
	std::string extra; // more JSON keys
};

constexpr uint64_t kScale     = 0x1B57C96; // "Render scale (fixed)"
constexpr uint64_t kScaleEnd  = 0x1B57CA9; // the end of its lea
constexpr uint64_t kHalf      = 0x94E3B10; // the constant 0.5
constexpr uint64_t kQuality   = 0x1B58CB2;
constexpr uint64_t kAvailable = 0x3DCE919;
constexpr uint64_t kOutput    = 0x3B46914;
constexpr uint64_t kHeight    = 0x3B4692D;
constexpr uint64_t kPoll      = 0x2FB2E51;
constexpr uint64_t kImport    = 0x7EE8E60; // what kAvailable calls: a stub near the end of the code, where the imports are
constexpr uint64_t kSlot      = 0x97B0100; // the import's place in the import table (made up)

// As the launcher writes them (launch.c ProMods, NativeRow; 3D resolution 0.5, output 1440p, DLSS quality).
std::vector<Row> Rows() {
	std::vector<Row> rows {
	    {"Render scale (fixed)", kScale, "7829D2E906010000C57828E0498D9680030000C57829F2E9F2000000C57828E0",
	     "7829D2E906010000C57828E0488D1567BE9807C57829F2E9F2000000C57828E0", ", \"float\": 0.5"},
	    {"Output 2560x1440 (native 1440p)", kOutput, "BA000F0000B980070000BE70080000",
	     "BA000F0000B9000A0000BE70080000", ""},
	    {"Output 2560x1440 (native 1440p)", kHeight, "BA38040000", "BAA0050000", ""},
	    {"Faster controller reading (2 ms)", kPoll, "8B87800300004C89F7C4E1FB2AC0C5FB5905493B",
	     "B802000000904C89F7C4E1FB2AC0C5FB5905493B", ""},
	    {"DLSS: quality mode", kQuality, "498D8EE80300008B09", "B903090000EB02EBF7", ""},
	    {"DLSS: upscaler available", kAvailable, "E842A5110485C07453", "B80100000085C07453", ", \"optional\": true"},
	};
	const std::pair<uint64_t, const char*> upsample[] = {
	    {0x1B5895E, "44"}, {0x1B5897E, "70"}, {0x1B5899E, "68"}, {0x1B589BE, "3C"}, {0x1B589DE, "54"},
	    {0x1B589FE, "60"}, {0x1B58A1E, "34"}, {0x1B58A3E, "4C"}, {0x1B58A5E, "6C"}, {0x1B58A7E, "50"},
	    {0x1B58A9E, "2C"}, {0x1B58ABE, "48"}, {0x1B58ADE, "74"}, {0x1B58AF7, "58"}, {0x1B58B17, "64"},
	    {0x1B58B37, "5C"}, {0x1B58B57, "28"}, {0x1B58B84, "38"}, {0x1B58BA4, "30"}};
	int n = 0;
	for (const auto& [address, field]: upsample) {
		rows.push_back({"DLSS: temporal upsample " + std::to_string(++n), address,
		                std::string("418B8E") + field + "0500008988E0010000", "C780E0010000020000000F1F00", ""});
	}
	return rows;
}

// A copy of the game: a few pieces of code and one of read-only data, at their real addresses.
class Game {
public:
	using Move = std::function<uint64_t(uint64_t)>;

	explicit Game(const Move& move): m_move(move), m_image(new uint8_t[kSize + 0x10000]) {
		std::mt19937_64 random(1234);
		for (const auto& [from, size, flags]: kPieces) {
			// Code: "mov rax, <8 random bytes>; mov rcx, [rbp + x]; nop; nop" over and over, so that it decodes.
			for (uint64_t i = 0; i + 16 <= size; i += 16) {
				const uint64_t value = random() & 0x7f7f7f7f7f7f7f7fu;
				const uint64_t head  = 0xB848;
				const uint64_t tail  = 0x9090004D8B48u | (random() & 0x7fu) << 24u;
				std::memcpy(m_image.get() + from + i, &head, 2);
				std::memcpy(m_image.get() + from + i + 2, &value, 8);
				std::memcpy(m_image.get() + from + i + 10, &tail, 6);
			}
		}
		// The edits start and end between two instructions.
		for (const auto& row: Rows()) {
			std::memset(At(move(row.address)) - 16, 0x90, 16 + row.off.size() / 2 + 8);
		}
		for (const auto& row: Rows()) {
			Put(move(row.address), Hex(row.off));
		}
		*At(move(kScale) - 1) = 0xC5; // except this one: inside a vmovaps
		const float half = 0.5f;
		std::memcpy(At(move(kHalf)), &half, 4);
		Import(kImport);
	}

	// An import stub, "jmp [rip+x]".
	void Import(uint64_t rva) {
		const auto disp = static_cast<int32_t>(static_cast<int64_t>(kSlot) - static_cast<int64_t>(rva + 6));
		Put(rva, Hex("FF25"));
		std::memcpy(At(rva + 2), &disp, 4);
	}

	// "call <to>; test eax, eax; je +0x53", as the game asks for an upscaler.
	void Check(uint64_t rva, uint64_t to) {
		const auto disp = static_cast<int32_t>(static_cast<int64_t>(to) - static_cast<int64_t>(rva + 5));
		Put(rva, Hex("E80000000085C07453"));
		std::memcpy(At(rva + 1), &disp, 4);
	}

	// The game and the edits as files, for what is asked before the start.
	std::filesystem::path Folder(bool upscaler = true) {
		const auto folder = std::filesystem::temp_directory_path() / "kyty_game_patch_tests";
		std::filesystem::create_directories(folder);
		WriteElf(folder / "eboot.bin");
		WritePlan(folder / "patch.json", upscaler);
		return folder;
	}

	uint8_t* At(uint64_t rva) { return m_image.get() + rva; }
	uint64_t Now(uint64_t address) const { return m_move(address); }
	void     Put(uint64_t rva, const Bytes& bytes) { std::memcpy(At(rva), bytes.data(), bytes.size()); }
	bool     Holds(uint64_t rva, const std::string& hex) {
        const auto bytes = Hex(hex);
        return std::memcmp(At(rva), bytes.data(), bytes.size()) == 0;
	}

	// The float the 3D resolution edit makes the game read.
	float Scale() {
		int32_t disp = 0;
		std::memcpy(&disp, At(m_move(kScale) + 15), 4);
		float value = 0;
		std::memcpy(&value, At(m_move(kScale) + (kScaleEnd - kScale) + disp), 4);
		return value;
	}

	void InstallSpeedMeter() {
		Loader::Program program;
		program.base_vaddr  = reinterpret_cast<uint64_t>(m_image.get());
		program.mapped_size = kSize;
		Loader::GamePatch::ApplyBuiltIn(&program);
	}

	// Applies the rows; returns the changed addresses.
	std::vector<uint64_t> Apply() {
		const auto folder = Folder();

		std::map<uint64_t, Bytes> before;
		for (const auto& [from, size, flags]: kPieces) {
			before[from] = Bytes(At(from), At(from) + size);
		}
		Loader::Program program;
		program.file_name   = folder / "eboot.bin";
		program.elf         = std::make_unique<Loader::Elf64>();
		program.base_vaddr  = reinterpret_cast<uint64_t>(m_image.get());
		program.mapped_size = kSize;
		program.elf->Open(program.file_name);
		CHECK(program.elf->IsValid());
		CHECK(Loader::GamePatch::Apply(folder / "patch.json", &program, {&program}));
		std::vector<uint64_t> changed;
		for (const auto& [from, bytes]: before) {
			for (size_t i = 0; i < bytes.size(); i++) {
				if (At(from)[i] != bytes[i]) {
					changed.push_back(from + i);
				}
			}
		}
		return changed;
	}

private:
	struct Piece {
		uint64_t from;
		uint64_t size;
		uint32_t flags;
	};
	static constexpr uint64_t kSize = 0x9600000;
	static constexpr uint32_t kCode = Loader::PF_R | Loader::PF_X;
	static constexpr Piece    kPieces[] = {
        {0x1B40000, 0x20000, kCode}, {0x2FA0000, 0x18000, kCode}, {0x3B30000, 0x20000, kCode},
        {0x3DB0000, 0x20000, kCode}, {0x94D0000, 0x20000, Loader::PF_R},
        {0x7EE0000, 0x9000, kCode}};

	void WriteElf(const std::filesystem::path& path) {
		Loader::Elf64_Ehdr ehdr {};
		ehdr.e_ident[0]  = 0x7f;
		ehdr.e_ident[1]  = 'E';
		ehdr.e_ident[2]  = 'L';
		ehdr.e_ident[3]  = 'F';
		ehdr.e_ident[4]  = Loader::ELFCLASS64;
		ehdr.e_ident[5]  = Loader::ELFDATA2LSB;
		ehdr.e_ident[6]  = Loader::EV_CURRENT;
		ehdr.e_ident[7]  = Loader::ELFOSABI_FREEBSD;
		ehdr.e_type      = Loader::ET_DYNEXEC;
		ehdr.e_machine   = Loader::EM_X86_64;
		ehdr.e_version   = Loader::EV_CURRENT;
		ehdr.e_phoff     = sizeof(ehdr);
		ehdr.e_ehsize    = sizeof(ehdr);
		ehdr.e_phentsize = sizeof(Loader::Elf64_Phdr);
		ehdr.e_phnum     = static_cast<Loader::Elf64_Half>(std::size(kPieces) + 2);
		std::ofstream file(path, std::ios::binary);
		file.write(reinterpret_cast<const char*>(&ehdr), sizeof(ehdr));
		// The import table: its names, two symbols, one entry.
		struct {
			char               names[32] = "\0tU5e3f9gSiU#A#B";
			Loader::Elf64_Sym  symbols[2] {};
			Loader::Elf64_Rela rela {};
		} imports;
		imports.symbols[1].st_name = 1;
		imports.rela.r_offset      = kSlot;
		imports.rela.r_info        = uint64_t {1} << 32u | Loader::R_X86_64_JUMP_SLOT;
		const Loader::Elf64_Dyn dynamic[] = {
		    {Loader::DT_OS_STRTAB, {offsetof(decltype(imports), names)}},
		    {Loader::DT_OS_SYMTAB, {offsetof(decltype(imports), symbols)}},
		    {Loader::DT_OS_JMPREL, {offsetof(decltype(imports), rela)}},
		    {Loader::DT_OS_PLTRELSZ, {sizeof(imports.rela)}},
		    {Loader::DT_NULL, {0}}};
		uint64_t   offset = 0x1000;
		const auto header = [&](uint32_t type, uint32_t flags, uint64_t address, uint64_t size) {
			Loader::Elf64_Phdr phdr {};
			phdr.p_type   = type;
			phdr.p_flags  = flags;
			phdr.p_offset = offset;
			phdr.p_vaddr  = address;
			phdr.p_filesz = size;
			phdr.p_memsz  = size;
			file.write(reinterpret_cast<const char*>(&phdr), sizeof(phdr));
			offset += size;
		};
		for (const auto& piece: kPieces) {
			header(Loader::PT_LOAD, piece.flags, piece.from, piece.size);
		}
		header(Loader::PT_DYNAMIC, 0, 0, sizeof(dynamic));
		header(Loader::PT_OS_DYNLIBDATA, 0, 0, sizeof(imports));
		file.seekp(0x1000);
		for (const auto& piece: kPieces) {
			file.write(reinterpret_cast<const char*>(At(piece.from)), static_cast<std::streamsize>(piece.size));
		}
		file.write(reinterpret_cast<const char*>(dynamic), sizeof(dynamic));
		file.write(reinterpret_cast<const char*>(&imports), sizeof(imports));
	}

	static void WritePlan(const std::filesystem::path& path, bool upscaler) {
		std::ofstream file(path);
		file << "{\"id\": \"PPSA23566\", \"version\": \"01.006.000\", \"process\": \"eboot.bin\", \"mods\": [";
		const char* comma = "";
		for (const auto& row: Rows()) {
			if (!upscaler && row.name.starts_with("DLSS")) {
				continue;
			}
			file << comma << "{\"name\": \"" << row.name << "\", \"memory\": [{\"offset\": \"0x" << std::hex
			     << row.address << "\", \"off\": \"" << row.off << "\", \"on\": \"" << row.on << "\"" << row.extra
			     << "}]}";
			comma = ",\n";
		}
		file << "]}";
	}

	Move                       m_move;
	std::unique_ptr<uint8_t[]> m_image;
};

// 01.004 has the same code lower: by 0 at the start of the file to 0x128C0 in the middle.
uint64_t Older(uint64_t address) {
	return address < 0x2000000   ? address - 0x4A40
	       : address < 0x3000000 ? address - 0x9120
	       : address < 0x3C00000 ? address - 0xB3E0
	       : address < 0x5000000 ? address - 0xC510
	                             : address - 0x7C44;
}

// The upscaling edits, the output size and the 3D resolution are in, whole.
void CheckAll(Game& game, bool available) {
	for (const auto& row: Rows()) {
		if (row.name == "Render scale (fixed)" || row.name == "DLSS: upscaler available" || row.address == kPoll) {
			continue;
		}
		if (!game.Holds(game.Now(row.address), row.on)) {
			std::printf("not applied: %s\n", row.name.c_str());
			g_failed++;
		}
	}
	CHECK(game.Holds(game.Now(kPoll), "B80200000090" "4C89F7C4E1FB2AC0C5FB5905"));
	CHECK(game.Holds(game.Now(kAvailable), "B80100000085C07453") == available);
	CHECK(game.Scale() == 0.5f);
	CHECK(Loader::GamePatch::PssrQuality() == 3);
}

// What differs between versions around the edits: call targets, the data the code reads.
void OtherTargets(Game& game) {
	game.Put(game.Now(kAvailable) + 1, Hex("9187F203"));
	game.Put(game.Now(kPoll) + 18, Hex("A1C2"));
}

void SameVersion() {
	Game       game([](uint64_t address) { return address; });
	const auto changed = game.Apply();
	CheckAll(game, true);
	CHECK(game.Holds(kScale, Rows()[0].on)); // the edit as it is
	CHECK(!changed.empty());
}

void OlderVersion() {
	Game game(Older);
	OtherTargets(game);
	// The short edits' bytes are in other places as well, one of them near.
	game.Put(0x1B42000, Hex("498D8EE80300008B09"));
	game.Put(0x3B31000, Hex("BA38040000"));
	game.Put(game.Now(kHeight) + 0x40, Hex("BA38040000"));
	const auto changed = game.Apply();
	CheckAll(game, false); // the check itself moved: not needed in PS5 Pro mode, left as it is
	CHECK(game.Holds(game.Now(kAvailable), "E89187F20385C07453"));
	CHECK(game.Holds(0x1B42000, "498D8EE80300008B09"));
	CHECK(game.Holds(0x3B31000, "BA38040000"));
	CHECK(game.Holds(game.Now(kHeight) + 0x40, "BA38040000"));
	for (const auto address: changed) {
		const auto rows = Rows();
		CHECK(std::any_of(rows.begin(), rows.end(), [&](const Row& row) {
			return address >= game.Now(row.address) && address < game.Now(row.address) + row.off.size() / 2;
		}));
	}
}

// The function grew a little between two edits: the quality edit is not exactly beside the others.
void GrownFunction() {
	Game game([](uint64_t address) { return Older(address) + (address == kQuality ? 0x23 : 0); });
	OtherTargets(game);
	game.Put(0x1B42000, Hex("498D8EE80300008B09"));
	game.Apply();
	CheckAll(game, false);
	CHECK(game.Holds(0x1B42000, "498D8EE80300008B09"));
}

// The code is where it was, the constant is not.
void MovedConstant() {
	Game game([](uint64_t address) { return address == kHalf ? address + 0x1234 : address; });
	game.Apply();
	CheckAll(game, true);
	CHECK(!game.Holds(kScale, Rows()[0].on));
}

// A dump whose upscaler check was made to answer "no".
void PatchedCheck() {
	Game game(Older);
	OtherTargets(game);
	game.Put(game.Now(kAvailable), Hex("B80000000085C07453"));
	game.Apply();
	CheckAll(game, true);
}

void SetSwitch(const char* name, const char* value) {
#ifdef _WIN32
	_putenv_s(name, value != nullptr ? value : "");
#else
	value != nullptr ? setenv(name, value, 1) : unsetenv(name);
#endif
}

bool SwitchIs(const char* name, const char* value) {
	const char* now = std::getenv(name);
	return value == nullptr ? now == nullptr : now != nullptr && std::strcmp(now, value) == 0;
}

// The upscaler without the PS5 Pro mode (KYTY_TRINITY_MODE=0): the game's own check can say "no upscaler" there, so the
// edit that answers for it is needed. Asked before the start, on the files (which decides the mode), and then as applied:
// all of the upscaling edits or none. `check` is where the check is, 0 = it must not be found.
void BaseModeGame(const char* what, Game& game, uint64_t check, const std::vector<uint64_t>& untouched = {}) {
	using Loader::GamePatch::UpscalerEdits;
	const int failed = g_failed;
	SetSwitch("KYTY_TRINITY_MODE", "0");
	const auto folder = game.Folder();
	CHECK(Loader::GamePatch::FindUpscalerEdits(folder / "patch.json", folder / "eboot.bin") ==
	      (check != 0 ? UpscalerEdits::Fit : UpscalerEdits::Missing));
	Loader::GamePatch::DecideUpscalerMode(folder / "patch.json", folder / "eboot.bin");
	CHECK(SwitchIs("KYTY_TRINITY_MODE", check != 0 ? "0" : "1"));
	// Applied without the PS5 Pro mode also where the start above has just kept it.
	SetSwitch("KYTY_TRINITY_MODE", "0");
	std::map<uint64_t, Bytes> before;
	for (const auto at: untouched) {
		before[at] = Bytes(game.At(at), game.At(at) + 9);
	}
	game.Apply();
	for (const auto& [at, bytes]: before) {
		CHECK(std::memcmp(game.At(at), bytes.data(), bytes.size()) == 0);
	}
	for (const auto& row: Rows()) {
		if (row.name.starts_with("DLSS: temporal upsample") || row.name == "DLSS: quality mode") {
			CHECK(game.Holds(game.Now(row.address), check != 0 ? row.on : row.off) ||
			      (check == 0 && !game.Holds(game.Now(row.address), row.on)));
		}
	}
	if (check != 0) {
		CHECK(game.Holds(check, "B80100000085C07453"));
	}
	// Every other edit is made, as always.
	CHECK(game.Scale() == 0.5f);
	CHECK(game.Holds(game.Now(kOutput), "BA000F0000B9000A0000BE70080000"));
	CHECK(game.Holds(game.Now(kPoll), "B80200000090" "4C89F7C4E1FB2AC0C5FB5905"));
	SetSwitch("KYTY_TRINITY_MODE", nullptr);
	std::printf("base mode, %s: %s\n", what, g_failed == failed ? "ok" : "FAILED");
}

void BaseMode() {
	const uint64_t at = Older(kAvailable);
	{
		Game game([](uint64_t address) { return address; });
		BaseModeGame("01.006", game, kAvailable);
	}
	// An older copy: what stands at the check's place, and what else.
	constexpr uint64_t kFunction = 0x3DB9000; // of the game's own
	const uint64_t     wrong     = at + 0x3000;
	const uint64_t     far_away  = 0x1B42000;
	const char* const  other     = "E89187F20385C07457"; // the check compiled a little differently
	const auto         older     = [&](const char* what, const std::function<void(Game&)>& setup, uint64_t check,
                             const std::vector<uint64_t>& untouched = {}) {
        Game game(Older);
        setup(game);
        BaseModeGame(what, game, check, untouched);
	};
	const auto place = [](Game& game, uint64_t where, uint64_t to) { // between two instructions
		std::memset(game.At(where) - 80, 0x90, 80 + 9 + 24);
		game.Check(where, to);
	};
	older("older, another import", [&](Game& g) { g.Import(kImport - 0x40), g.Check(at, kImport - 0x40); }, at);
	older("one far away as well", [&](Game& g) { g.Check(at, kImport), place(g, far_away, kImport); }, at, {far_away});
	older("alone, calls no import", [&](Game& g) { g.Check(at, kFunction); }, 0, {at});
	older("not there", [&](Game& g) { g.Put(at, Hex(other)); }, 0, {at});
	older("only one far away", [&](Game& g) { g.Put(at, Hex(other)), place(g, far_away, kImport); }, 0, {at, far_away});
	older("answered no", [&](Game& g) { g.Put(at, Hex("B80000000085C07453")); }, at);
	older("answered no, a wrong import near", [&](Game& g) { g.Put(at, Hex("B80000000085C07453")), place(g, wrong, kImport); }, at, {wrong});
	older("answered twice", [&](Game& g) { g.Put(at, Hex("B80100000085C07453")), g.Put(wrong, Hex("B80000000085C07453")); }, 0, {at, wrong});
	older("answered twice, an import near", [&](Game& g) { g.Put(at, Hex("B80100000085C07453")), g.Put(wrong, Hex("B80000000085C07453")), place(g, wrong + 0x1000, kImport); }, 0,
	      {at, wrong, wrong + 0x1000});
	older("answered only far away", [&](Game& g) { g.Put(at, Hex(other)), g.Put(far_away, Hex("B80000000085C07453")); }, 0, {at, far_away});
	// The layouts of a review, A to H.
	older("A two near, both imports", [&](Game& g) { g.Check(at, kImport), place(g, wrong, kImport); }, 0, {at, wrong});
	older("B a wrong one near, no import", [&](Game& g) { g.Check(at, kImport), g.Check(at + 0x10, kFunction); }, 0, {at, at + 0x10});
	older("D the check no import, a wrong import near", [&](Game& g) { g.Check(at, kFunction), place(g, wrong, kImport); }, 0, {at, wrong});
	older("E answered yes, a wrong import near", [&](Game& g) { g.Put(at, Hex("B80100000085C07453")), place(g, wrong, kImport); }, at, {wrong});
	older("F not there, one near, no import", [&](Game& g) { g.Put(at, Hex(other)), place(g, wrong, kFunction); }, 0, {at, wrong});
	older("G answered yes", [&](Game& g) { g.Put(at, Hex("B80100000085C07453")); }, at);
	older("H answered yes with other bytes", [&](Game& g) { g.Put(at, Hex("31C0FFC09085C07453")); }, 0, {at});
	// C is the one that stays open: the check compiled differently and one wrong place near that calls an import. The wrong
	// one is taken. When the import's name is known and compared, this expects 0 and {at, wrong}.
	older("C (still open) not there, a wrong import near", [&](Game& g) { g.Put(at, Hex(other)), place(g, wrong, kImport); }, wrong, {at});
	{
		Game game(Older);
		OtherTargets(game);
		game.Put(game.Now(0x1B58A3E), Hex("418B8E4C0600008988E0010000"));
		BaseModeGame("older, another upscaling edit not there", game, 0, {at});
	}
	{ // The PS5 Pro mode by name, and nothing said (the title profile then turns it on): as before.
		for (const char* mode: {"1", static_cast<const char*>(nullptr)}) {
			SetSwitch("KYTY_TRINITY_MODE", mode);
			Game game(Older);
			OtherTargets(game);
			game.Apply();
			CheckAll(game, false);
			CHECK(game.Holds(at, "E89187F20385C07453"));
		}
		SetSwitch("KYTY_TRINITY_MODE", nullptr);
	}
	{ // Files that say nothing.
		using Loader::GamePatch::FindUpscalerEdits;
		using Loader::GamePatch::UpscalerEdits;
		SetSwitch("KYTY_TRINITY_MODE", "0");
		Game       game([](uint64_t address) { return address; });
		const auto folder = game.Folder(false);
		CHECK(FindUpscalerEdits(folder / "patch.json", folder / "eboot.bin") == UpscalerEdits::None);
		CHECK(FindUpscalerEdits({}, folder / "eboot.bin") == UpscalerEdits::None);
		(void)game.Folder();
		CHECK(FindUpscalerEdits(folder / "patch.json", folder / "no eboot.bin") == UpscalerEdits::Missing);
		CHECK(FindUpscalerEdits(folder / "patch.json", folder / "patch.json") == UpscalerEdits::Missing);
		SetSwitch("KYTY_TRINITY_MODE", nullptr);
		Game older(Older); // one edit less is not "all", also where the check may be left out
		OtherTargets(older);
		(void)older.Folder();
		CHECK(FindUpscalerEdits(folder / "patch.json", folder / "eboot.bin") == UpscalerEdits::Missing);
	}
}

// What the PS5 Pro mode has against a lost card comes with the upscaler without it, and with nothing else.
void BaseModeProtection() {
	const char* const names[] = {"KYTY_TRINITY_MODE", "KYTY_DLSS_DIR", "KYTY_FSR_DIR", "KYTY_DEBUG_LOOP_GUARD",
	                             "KYTY_DEBUG_LOOP_GUARD_TIGHT", "KYTY_SKIP_UNTRANSLATABLE", "KYTY_HTILE_LATE_CLEAR"};
	const auto        start   = [&](const char* mode, const char* dlss, const char* fsr) { // as main.cpp does
		for (const char* name: names) {
			SetSwitch(name, nullptr);
		}
		SetSwitch("KYTY_TRINITY_MODE", mode), SetSwitch("KYTY_DLSS_DIR", dlss), SetSwitch("KYTY_FSR_DIR", fsr);
		if (Common::UpscalerWithoutPro()) {
			Common::ProtectUpscalerWithoutPro();
		}
		return Common::UpscalerWithoutPro();
	};
	for (const bool fsr: {false, true}) {
		CHECK(start("0", fsr ? nullptr : "dlss", fsr ? "fsr" : nullptr));
		CHECK(SwitchIs("KYTY_DEBUG_LOOP_GUARD", "1000000"));
		const char* tight = std::getenv("KYTY_DEBUG_LOOP_GUARD_TIGHT");
		CHECK(tight != nullptr && std::strncmp(tight, "256:", 4) == 0);
		const Common::Switches::HashList list(tight != nullptr ? tight + 4 : nullptr);
		CHECK(list.hashes.size() == 7 && list.Contains(0xe8c00dcb6eb206a2) && list.Contains(0x5f131363b01fe111));
		CHECK(SwitchIs("KYTY_SKIP_UNTRANSLATABLE", "1"));
		CHECK(SwitchIs("KYTY_HTILE_LATE_CLEAR", nullptr));
	}
	const char* const off[][3] = {{"0", nullptr, nullptr}, {"0", "", ""}, {"1", "dlss", nullptr}, {"1", nullptr, "fsr"},
	                              {nullptr, "dlss", nullptr}, {nullptr, nullptr, nullptr}};
	for (const auto& [mode, dlss, fsr]: off) {
		CHECK(!start(mode, dlss, fsr));
		for (const char* name: {"KYTY_DEBUG_LOOP_GUARD", "KYTY_DEBUG_LOOP_GUARD_TIGHT", "KYTY_SKIP_UNTRANSLATABLE"}) {
			CHECK(SwitchIs(name, nullptr));
		}
	}
	for (const char* name: names) {
		SetSwitch(name, nullptr);
	}
}

void NoConstant() {
	Game game(Older);
	OtherTargets(game);
	game.Put(game.Now(kHalf), Hex("00000000"));
	game.Apply();
	CHECK(game.Holds(game.Now(kScale), Rows()[0].off));
	CHECK(game.Holds(game.Now(kQuality), "B903090000EB02EBF7"));
}

// One upscaling edit is not in this copy: none is made.
void HalfUpscaler() {
	Game game(Older);
	OtherTargets(game);
	game.Put(game.Now(0x1B58A3E), Hex("418B8E4C0600008988E0010000"));
	game.Apply();
	CHECK(game.Holds(game.Now(kQuality), "498D8EE80300008B09"));
	CHECK(game.Holds(game.Now(0x1B5895E), "418B8E440500008988E0010000"));
	CHECK(game.Scale() == 0.5f);
}

// Two places look like the controller loop: neither is touched.
void TwoControllerLoops() {
	Game game(Older);
	OtherTargets(game);
	game.Put(0x2FA1000, Hex("8B87800300004C89F7C4E1FB2AC0C5FB59051111"));
	game.Apply();
	CHECK(game.Holds(game.Now(kPoll), "8B8780030000"));
	CHECK(game.Holds(0x2FA1000, "8B8780030000"));
	CHECK(game.Scale() == 0.5f);
}

// The game speed meter hooks the function the game's clock code calls. Another version has it elsewhere, and
// here another function with the same first instructions at the old address: that one stays as it is.
void SpeedMeter() {
	constexpr uint64_t Old      = 0x14FF390;
	const std::string  prologue = "554889E541574156";
	const auto         call     = [](uint64_t at, uint64_t to) {
        Bytes         bytes {0xE8, 0, 0, 0, 0};
        const int32_t offset = static_cast<int32_t>(static_cast<int64_t>(to) - static_cast<int64_t>(at + 5));
        std::memcpy(bytes.data() + 1, &offset, 4);
        return bytes;
	};
	for (const uint64_t converter: {Old, Old - 0x3A20}) {
		Game game([](uint64_t address) { return address; });
		game.Put(0x35156, Hex("488B4320"));
		game.Put(0x3517B, Hex("488B4320"));
		game.Put(0x3517F, Hex("498946084D8966104D896618"));
		game.Put(0x353CA, Hex("482B4338488D7DC8"));
		game.Put(0x35173, call(0x35173, converter));
		game.Put(0x3539D, call(0x3539D, converter));
		game.Put(Old, Hex(prologue));
		game.Put(converter, Hex(prologue));
		game.InstallSpeedMeter();
		CHECK(!game.Holds(converter, prologue));
		CHECK(converter == Old || game.Holds(Old, prologue));
	}
}

// The game a cheat file is for, read before the start when the game folder has no param.json.
void CheatFileTitle() {
	const auto folder = std::filesystem::temp_directory_path() / "kyty_game_patch_tests";
	std::filesystem::create_directories(folder);
	const auto file  = folder / "title.json";
	const auto title = [&](const char* text) {
		std::ofstream(file, std::ios::binary) << text;
		return Loader::GamePatch::TitleId(file);
	};
	CHECK(title(R"({"name": "x", "id": "PPSA23566", "version": "01.006.000", "mods": []})") == "PPSA23566");
	CHECK(title(R"({"name": "x", "mods": []})").empty());
	CHECK(title(R"({"id": 23566, "mods": []})").empty());
	CHECK(title(R"(["PPSA23566"])").empty());
	CHECK(title("{ not json").empty());
	CHECK(title("").empty());
	CHECK(Loader::GamePatch::TitleId({}).empty());
	CHECK(Loader::GamePatch::TitleId(folder / "no such file.json").empty());

	// The scale is read from the same file.
	CHECK(title(R"({"id": "PPSA23566", "mods": [{"gpu_timestamp_scale": 200}]})") == "PPSA23566");
	CHECK(Loader::GamePatch::TimestampScale(file) == 200);
	CHECK(title("{ not json").empty());
	CHECK(Loader::GamePatch::TimestampScale(file) == 0);
	CHECK(Loader::GamePatch::TimestampScale({}) == 0);
}

} // namespace

// eboot.bin files made up here: an ELF or a SELF with UFC 6's code at its addresses, and what is told from it.
struct Eboot {
	std::vector<uint8_t> bytes;
	uint64_t             code = 0; // where address 0 is in the file

	Eboot(bool self, uint64_t size, uint64_t packed = 0) {
		const uint64_t elf = self ? 32 + 32 * 3 : 0;
		code               = elf + 0x4000;
		bytes.assign(code + size, 0x90);
		std::fill_n(bytes.begin(), code, uint8_t {0});
		const auto put = [&](uint64_t at, uint64_t value, int count) { std::memcpy(&bytes[at], &value, count); };
		if (self) {
			put(0, 0x1D3D154F, 4), put(24, 3, 2);
			put(32, 1u << 20u, 8);          // a table entry that is not a segment's data
			put(64, 0x800u | 1u << 20u, 8), put(72, code, 8), put(80, size - packed, 8), put(88, size, 8);
		}
		put(elf, 0x464C457F, 4), put(elf + 32, 64, 8), put(elf + 54, 56, 2), put(elf + 56, 2, 2);
		put(elf + 64, 6, 4), put(elf + 64 + 32, 112, 8); // PT_PHDR
		const uint64_t load = elf + 64 + 56;
		put(load, 1, 4), put(load + 8, 0x4000, 8), put(load + 32, size, 8);
	}
	void Put(uint64_t address, const char* hex) {
		const auto data = Hex(hex);
		std::copy(data.begin(), data.end(), bytes.begin() + static_cast<int64_t>(code + address));
	}
	std::string Version() {
		const auto read = [](void* context, uint64_t offset, void* out, uint32_t size) {
			const auto& b = *static_cast<std::vector<uint8_t>*>(context);
			if (offset > b.size() || b.size() - offset < size) {
				return 0;
			}
			std::memcpy(out, b.data() + offset, size);
			return 1;
		};
		const char* version = Ufc6VersionFromCode(read, &bytes);
		return version != nullptr ? version : "none";
	}
};

void Check(bool ok, const std::string& what) {
	if (!ok) {
		std::printf("FAILED: %s\n", what.c_str());
		g_failed++;
	}
}

void KnownByCode() {
	const auto clock = [](Eboot& e) {
		e.Put(0x35156, "488B43204D89EC4C2B6338488D7DC8488945C8"), e.Put(0x3517B, "488B4320"), e.Put(0x3538F, "C4C17A104704");
	};
	const auto newer = [](Eboot& e) {
		e.Put(kOutput, "BA000F0000B9000A0000BE70080000"); // with another output size in the file
		e.Put(kPoll, "B802000000904C89F7C4E1FB2AC0C5FB5905493B");
	};
	for (const bool self: {false, true}) {
		const std::string kind = self ? "SELF " : "ELF ";
		Eboot             v6(self, 0x3C00000);
		Check(v6.Version() == "none", kind + "another game");
		clock(v6);
		Check(v6.Version() == "01.004.000", kind + "01.004");
		newer(v6);
		Check(v6.Version() == "01.006.000", kind + "01.006");
		v6.Put(0x35156, "E9A54BEB079090909090909090909090909090"), v6.Put(0x3517B, "488B45C0"), v6.Put(0x3538F, "E9EC49EB0790");
		Check(v6.Version() == "01.006.000", kind + "01.006 with a speed mod in the file");
		Eboot v4(self, 0x3C00000);
		v4.Put(0x35156, "E9E534EA079090909090909090909090909090"), v4.Put(0x3517B, "488B45C0"), v4.Put(0x3538F, "E92C33EA0790");
		Check(v4.Version() == "01.004.000", kind + "01.004 with a speed mod in the file");
		Eboot small(self, 0x30000);
		Check(small.Version() == "none", kind + "a small program");
		for (const size_t cut: {size_t {0}, size_t {10}, size_t {40}, size_t {100}, size_t {200}, size_t {0x4100}}) {
			Eboot e = v6;
			e.bytes.resize(cut);
			Check(e.Version() == "none", kind + "cut off after " + std::to_string(cut));
		}
	}
	Eboot packed(true, 0x3C00000, 16);
	clock(packed), newer(packed);
	Check(packed.Version() == "none", "a packed SELF");
	// Numbers from a broken file must not lead anywhere.
	std::mt19937 random(7);
	for (int i = 0; i < 20000; i++) {
		static Eboot e(true, 0x36000);
		auto         saved = e.bytes;
		for (int k = 0; k < 6; k++) {
			e.bytes[random() % 0x180] = static_cast<uint8_t>(random());
		}
		(void)e.Version();
		std::copy_n(saved.begin(), 0x180, e.bytes.begin());
	}
}

int main() {
	const std::pair<const char*, void (*)()> tests[] = {
	    {"known by its code", KnownByCode},
	    {"same version", SameVersion},         {"older version", OlderVersion},
	    {"grown function", GrownFunction},     {"moved constant", MovedConstant},
	    {"patched check", PatchedCheck},       {"without the PS5 Pro mode", BaseMode},
	    {"protection without the PS5 Pro mode", BaseModeProtection},
	    {"no constant", NoConstant},
	    {"half an upscaler", HalfUpscaler},    {"two controller loops", TwoControllerLoops},
	    {"speed meter", SpeedMeter},           {"cheat file title", CheatFileTitle}};
	for (const auto& [name, run]: tests) {
		std::printf("--- %s\n", name);
		run();
	}
	std::printf("%s\n", g_failed == 0 ? "game patch tests passed" : "game patch tests FAILED");
	return g_failed == 0 ? 0 : 1;
}
