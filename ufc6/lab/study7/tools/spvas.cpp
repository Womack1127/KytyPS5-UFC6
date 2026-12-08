// spvas: SPIR-V text <-> binary with the study tree's SPIRV-Tools (as / dis).
//   spvas as <in.spvasm> <out.spv>      spvas dis <in.spv> <out.spvasm>
#include <spirv-tools/libspirv.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
int main(int argc, char** argv) {
	if (argc != 4) return 1;
	std::ifstream f(argv[2], std::ios::binary);
	std::string   in((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	spv_context   ctx = spvContextCreate(SPV_ENV_VULKAN_1_3);
	spv_diagnostic diag = nullptr;
	if (std::strcmp(argv[1], "as") == 0) {
		spv_binary bin = nullptr;
		if (spvTextToBinaryWithOptions(ctx, in.data(), in.size(), SPV_TEXT_TO_BINARY_OPTION_PRESERVE_NUMERIC_IDS, &bin, &diag) != SPV_SUCCESS) {
			spvDiagnosticPrint(diag);
			return 2;
		}
		std::ofstream o(argv[3], std::ios::binary);
		o.write(reinterpret_cast<const char*>(bin->code), bin->wordCount * 4);
		return 0;
	}
	spv_text txt = nullptr;
	if (spvBinaryToText(ctx, reinterpret_cast<const uint32_t*>(in.data()), in.size() / 4,
	                    SPV_BINARY_TO_TEXT_OPTION_FRIENDLY_NAMES | SPV_BINARY_TO_TEXT_OPTION_NO_HEADER, &txt, &diag) != SPV_SUCCESS) {
		spvDiagnosticPrint(diag);
		return 2;
	}
	std::ofstream o(argv[3], std::ios::binary);
	o.write(txt->str, txt->length);
	return 0;
}
