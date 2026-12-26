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
		const auto folder = std::filesystem::temp_directory_path() / "kyty_game_patch_tests";
		std::filesystem::create_directories(folder);
		WriteElf(folder / "eboot.bin");
		WritePlan(folder / "patch.json");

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
        {0x3DB0000, 0x20000, kCode}, {0x94D0000, 0x20000, Loader::PF_R}};

	static void WriteElf(const std::filesystem::path& path) {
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
		ehdr.e_phnum     = static_cast<Loader::Elf64_Half>(std::size(kPieces));
		std::ofstream file(path, std::ios::binary);
		file.write(reinterpret_cast<const char*>(&ehdr), sizeof(ehdr));
		for (const auto& piece: kPieces) {
			Loader::Elf64_Phdr phdr {};
			phdr.p_type   = Loader::PT_LOAD;
			phdr.p_flags  = piece.flags;
			phdr.p_vaddr  = piece.from;
			phdr.p_filesz = piece.size;
			phdr.p_memsz  = piece.size;
			file.write(reinterpret_cast<const char*>(&phdr), sizeof(phdr));
		}
	}

	static void WritePlan(const std::filesystem::path& path) {
		std::ofstream file(path);
		file << "{\"id\": \"PPSA23566\", \"version\": \"01.006.000\", \"process\": \"eboot.bin\", \"mods\": [";
		const char* comma = "";
		for (const auto& row: Rows()) {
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
	    {"patched check", PatchedCheck},       {"no constant", NoConstant},
	    {"half an upscaler", HalfUpscaler},    {"two controller loops", TwoControllerLoops},
	    {"speed meter", SpeedMeter},           {"cheat file title", CheatFileTitle}};
	for (const auto& [name, run]: tests) {
		std::printf("--- %s\n", name);
		run();
	}
	std::printf("%s\n", g_failed == 0 ? "game patch tests passed" : "game patch tests FAILED");
	return g_failed == 0 ? 0 : 1;
}
