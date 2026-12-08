// Exports ooz's Kraken/Mermaid/Selkie/Leviathan decoder (lab/seed/ooz-src/kraken.cpp, GPL-3.0+) to Python.
#include <cstddef>
typedef unsigned char byte;
int Kraken_Decompress(const byte* src, size_t src_len, byte* dst, size_t dst_len);
extern "C" __declspec(dllexport) int ooz_decompress(const byte* src, size_t src_len, byte* dst, size_t dst_len) {
	return Kraken_Decompress(src, src_len, dst, dst_len);
}
