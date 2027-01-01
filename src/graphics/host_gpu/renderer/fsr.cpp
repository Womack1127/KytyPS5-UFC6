// Mostly from PORTHEON by XAndromedaXR, November 2026 (GPL-2.0).
// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/fsr.h"

#include "common/switches.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/ffxGuard.h"
#include "graphics/presentation/systemOverlay.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h:
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#endif

// AMD FidelityFX API headers (MIT, AMD FSR SDK 2.4.0, 3rdparty/FidelityFX/license.md).
#include "api/include/ffx_api.h"
#include "api/include/ffx_api_types.h"
#include "api/include/vk/ffx_api_vk.h"
#include "upscalers/include/ffx_upscale.h"

// PORTHEON 2026-11-14 (see fsr.h). Written against the FidelityFX API: five exports of AMD's
// runtime, descriptor structures chained by pNext.
namespace Libs::Graphics::Fsr {

struct Context {
	ffxContext  ffx           = nullptr;
	uint32_t    output_width  = 0;
	uint32_t    output_height = 0;
	uint32_t    flags         = 0; // FFX create flags
	bool        reverse_depth = false;
	bool        auto_exposure = false;
	bool        first         = true;
	std::string name;
};

namespace {

struct Api {
	PfnFfxCreateContext  create    = nullptr;
	PfnFfxDestroyContext destroy   = nullptr;
	PfnFfxConfigure      configure = nullptr;
	PfnFfxQuery          query     = nullptr;
	PfnFfxDispatch       dispatch  = nullptr;
};

#ifdef _WIN32
HMODULE g_module = nullptr;
#else
void* g_module = nullptr;
#endif
FfxGuard g_guard {"FSR", [] { ShowOffNotice(SwitchedOff::Fsr); }};
Api                   g_api {};
bool                  g_active      = false;
VkDeviceContext       g_device      = {};
uint64_t              g_override_id = 0; // 0: AMD's runtime chooses
float                 g_sharpness   = 0.3f;
bool                  g_log         = false;
std::mutex            g_contexts_mutex;
std::vector<Context*> g_contexts; // live contexts, destroyed by Shutdown at the latest

void Say(const char* text) {
	std::printf("%s\n", text);
	std::fflush(stdout);
}

// "FSR: not loaded: <reason>" (the launcher reads it).
void NotLoaded(const std::string& reason) {
	Say(("FSR: not loaded: " + reason).c_str());
}

void Warn(const char* text, uint32_t code) {
	std::printf("WARNING: FSR: %s (%u); the upscale stays linear.\n", text, code);
	std::fflush(stdout);
}

// AMD's messages (KYTY_FSR_LOG=1).
void Message(uint32_t type, const wchar_t* message) {
	std::printf("FSR %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning",
	            message != nullptr ? message : L"");
	std::fflush(stdout);
}

#ifdef _WIN32
std::wstring EnvironmentW(const wchar_t* name) {
	// The wide environment: a folder with characters outside the ANSI code page stays exact.
	const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
	if (size <= 1) {
		return {};
	}
	std::wstring value(size, L'\0');
	const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
	value.resize(length < size ? length : 0);
	return value;
}

std::string Narrow(const std::wstring& text) {
	const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
	if (size <= 1) {
		return {};
	}
	std::string out(static_cast<size_t>(size - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), size, nullptr, nullptr);
	return out;
}

bool FileExists(const std::wstring& path) {
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// Authenticode through wintrust.dll and crypt32.dll, loaded from System32 only when FSR is asked
// for (no import for every other session).
struct Trust {
	decltype(&WinVerifyTrust)                 verify      = nullptr;
	decltype(&WTHelperProvDataFromStateData)  provider    = nullptr;
	decltype(&WTHelperGetProvSignerFromChain) signer      = nullptr;
	decltype(&CertGetNameStringW)             name_string = nullptr;
};

bool LoadTrust(Trust& trust) {
	HMODULE wintrust = LoadLibraryExW(L"wintrust.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	HMODULE crypt32  = LoadLibraryExW(L"crypt32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (wintrust == nullptr || crypt32 == nullptr) {
		return false;
	}
	trust.verify = reinterpret_cast<decltype(trust.verify)>(
	    reinterpret_cast<void*>(GetProcAddress(wintrust, "WinVerifyTrust")));
	trust.provider = reinterpret_cast<decltype(trust.provider)>(
	    reinterpret_cast<void*>(GetProcAddress(wintrust, "WTHelperProvDataFromStateData")));
	trust.signer = reinterpret_cast<decltype(trust.signer)>(
	    reinterpret_cast<void*>(GetProcAddress(wintrust, "WTHelperGetProvSignerFromChain")));
	trust.name_string = reinterpret_cast<decltype(trust.name_string)>(
	    reinterpret_cast<void*>(GetProcAddress(crypt32, "CertGetNameStringW")));
	return trust.verify != nullptr && trust.provider != nullptr && trust.signer != nullptr &&
	       trust.name_string != nullptr;
}

// The certificate chain (or the time stamp's) could not be built from what this PC has: on a PC
// that never needed AMD's root (Sectigo) or the time stamp's root (DigiCert), Windows has not
// fetched it yet. Not the same as a file AMD did not sign.
bool ChainNotBuilt(LONG status) {
	return status == CERT_E_UNTRUSTEDROOT || status == CERT_E_CHAINING || status == TRUST_E_TIME_STAMP;
}

// One Authenticode check of the file (no revocation check); the signer's name when it is valid,
// else empty and why.
LONG VerifyOnce(const Trust& trust, const std::wstring& path, DWORD provider_flags, std::wstring& name,
                std::string& why) {
	WINTRUST_FILE_INFO file {};
	file.cbStruct      = sizeof(file);
	file.pcwszFilePath = path.c_str();
	WINTRUST_DATA data {};
	data.cbStruct            = sizeof(data);
	data.dwUIChoice          = WTD_UI_NONE;
	data.fdwRevocationChecks = WTD_REVOKE_NONE;
	data.dwUnionChoice       = WTD_CHOICE_FILE;
	data.pFile               = &file;
	data.dwStateAction       = WTD_STATEACTION_VERIFY;
	data.dwProvFlags         = provider_flags;
	GUID       action        = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	const LONG status        = trust.verify(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
	name.clear();
	why.clear();
	if (status != ERROR_SUCCESS) {
		char text[64];
		std::snprintf(text, sizeof(text), "signature check 0x%08lx", static_cast<unsigned long>(status));
		why = text;
	} else if (CRYPT_PROVIDER_DATA* provider = trust.provider(data.hWVTStateData); provider != nullptr) {
		CRYPT_PROVIDER_SGNR* signer = trust.signer(provider, 0, FALSE, 0);
		if (signer != nullptr && signer->csCertChain != 0 && signer->pasCertChain != nullptr &&
		    signer->pasCertChain[0].pCert != nullptr) {
			wchar_t buffer[256] {};
			trust.name_string(signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr,
			                  buffer, 256);
			name = buffer;
		}
		if (name.empty()) {
			why = "no signer certificate";
		}
	} else {
		why = "no signer data";
	}
	data.dwStateAction = WTD_STATEACTION_CLOSE;
	trust.verify(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
	return status;
}

// The signer's name when the file's Authenticode signature is valid, else empty and why. No
// revocation check. The first check uses only what this PC has (no network); when the chain or the
// time stamp cannot be built from that, Windows may fetch the missing root once (as it does for
// Explorer's signature tab; it keeps it for the next time) and the file is checked again. An
// expired signing certificate is retried too: then the time stamp's root is needed.
std::wstring SignerOf(const Trust& trust, const std::wstring& path, std::string& why, LONG& status) {
	std::wstring name;
	status = VerifyOnce(trust, path, WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE, name, why);
	if (ChainNotBuilt(status) || status == CERT_E_EXPIRED) {
		status = VerifyOnce(trust, path, WTD_REVOCATION_CHECK_NONE, name, why);
	}
	return name;
}
#endif

template <typename Function>
bool Bind(Function& function, const char* name) {
#ifdef _WIN32
	function = reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(g_module, name)));
#else
	(void)name;
	function = nullptr;
#endif
	return function != nullptr;
}

void Unload() {
#ifdef _WIN32
	if (g_module != nullptr && !g_guard.Crashed()) {
		FreeLibrary(g_module);
	}
#endif
	g_module = nullptr;
	g_api    = {};
	g_active = false;
}

FfxApiResource Resource(const Image& image, uint32_t state, uint32_t usage) {
	FfxApiResource resource {};
	resource.resource             = reinterpret_cast<void*>(image.image);
	resource.description.type     = FFX_API_RESOURCE_TYPE_TEXTURE2D;
	resource.description.format   = ffxApiGetSurfaceFormatVK(image.format);
	resource.description.width    = image.width;
	resource.description.height   = image.height;
	resource.description.depth    = 1;
	resource.description.mipCount = 1;
	resource.description.flags    = FFX_API_RESOURCE_FLAGS_NONE;
	resource.description.usage    = usage;
	resource.state                = state;
	return resource;
}

float FloatSwitch(const char* text, float fallback, float low, float high) {
	if (text == nullptr || text[0] == 0) {
		return fallback;
	}
	char*       end   = nullptr;
	const float value = std::strtof(text, &end);
	return end != text ? std::clamp(value, low, high) : fallback;
}

} // namespace

#ifdef _WIN32
bool VerifyAmdDirectory(const std::wstring& folder, const std::wstring& runtime_filename,
                        std::string& out_signer, std::string& out_reason) {
	out_signer.clear();
	out_reason.clear();
	if (folder.empty()) {
		out_reason = "empty folder";
		return false;
	}
	const std::wstring base = folder.back() == L'\\' || folder.back() == L'/' ? folder : folder + L"\\";
	Trust trust;
	if (!LoadTrust(trust)) {
		out_reason = "the Windows signature check is not available";
		return false;
	}
	std::wstring     runtime_signer;
	WIN32_FIND_DATAW found {};
	HANDLE           search = FindFirstFileW((base + L"amd_fidelityfx_*.dll").c_str(), &found);
	if (search == INVALID_HANDLE_VALUE) {
		out_reason = "no amd_fidelityfx DLL could be listed in folder";
		return false;
	}
	bool trusted = true;
	do {
		if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
			continue;
		}
		std::string        why;
		LONG               status = ERROR_SUCCESS;
		const std::wstring signer = SignerOf(trust, base + found.cFileName, why, status);
		if (signer.empty() && (ChainNotBuilt(status) || status == CERT_E_EXPIRED)) {
			// Signed, but the chain to the root (or the time stamp's) could not be built on this
			// PC (offline and the root never fetched), or the certificate expired without a time
			// stamp Windows could check.
			out_reason = (status == CERT_E_EXPIRED ? "AMD's signature of " + Narrow(found.cFileName) +
			                                             " has expired or its time stamp could not be checked"
			                                       : "Windows could not check AMD's signature of " +
			                                             Narrow(found.cFileName)) +
			             " (" + why + ")";
			trusted = false;
			break;
		}
		if (signer.empty() || signer.find(L"Advanced Micro Devices") == std::wstring::npos) {
			out_reason = Narrow(found.cFileName) + " is not signed by AMD (" +
			             (signer.empty() ? why : "signer " + Narrow(signer)) + ")";
			trusted = false;
			break;
		}
		if (_wcsicmp(found.cFileName, runtime_filename.c_str()) == 0) {
			runtime_signer = signer;
		}
	} while (FindNextFileW(search, &found) != 0);
	FindClose(search);
	if (!trusted) {
		return false;
	}
	if (runtime_signer.empty()) {
		out_reason = Narrow(runtime_filename) + " was not verified in folder";
		return false;
	}
	out_signer = Narrow(runtime_signer);
	return true;
}
#endif

bool Requested() {
#ifdef _WIN32
	return !EnvironmentW(L"KYTY_FSR_DIR").empty() && EnvironmentW(L"KYTY_DLSS_DIR").empty();
#else
	return false;
#endif
}

void Load() {
#ifdef _WIN32
	const std::wstring folder = EnvironmentW(L"KYTY_FSR_DIR");
	if (folder.empty()) {
		return;
	}
	if (!EnvironmentW(L"KYTY_DLSS_DIR").empty()) {
		NotLoaded("KYTY_DLSS_DIR is set too (DLSS wins)");
		return;
	}
	const std::wstring base = folder.back() == L'\\' || folder.back() == L'/' ? folder : folder + L"\\";
	// SDK 2.x: the loader, which finds the upscaler DLL beside itself; SDK 1.1: one DLL.
	std::wstring runtime;
	for (const wchar_t* name: {L"amd_fidelityfx_loader_vk.dll", L"amd_fidelityfx_vk.dll"}) {
		if (FileExists(base + name)) {
			runtime = name;
			break;
		}
	}
	if (runtime.empty()) {
		NotLoaded("no amd_fidelityfx_loader_vk.dll or amd_fidelityfx_vk.dll in KYTY_FSR_DIR");
		return;
	}
	// Every AMD FidelityFX DLL in the folder must carry a valid signature of Advanced Micro Devices
	// before anything there is loaded (the loader loads the others itself).
	std::string runtime_signer;
	std::string trust_reason;
	if (!VerifyAmdDirectory(folder, runtime, runtime_signer, trust_reason)) {
		NotLoaded(trust_reason);
		return;
	}
	g_module = LoadLibraryExW((base + runtime).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (g_module == nullptr) {
		const DWORD error = GetLastError();
		if (error == ERROR_MOD_NOT_FOUND) {
			// AMD's DLLs need MSVCP140.dll, VCRUNTIME140.dll and VCRUNTIME140_1.dll.
			NotLoaded("Microsoft Visual C++ 2015-2022 runtime missing");
		} else {
			NotLoaded(Narrow(runtime) + " could not be loaded (Windows error " + std::to_string(error) + ")");
		}
		return;
	}
	if (!Bind(g_api.create, "ffxCreateContext") || !Bind(g_api.destroy, "ffxDestroyContext") ||
	    !Bind(g_api.configure, "ffxConfigure") || !Bind(g_api.query, "ffxQuery") ||
	    !Bind(g_api.dispatch, "ffxDispatch")) {
		NotLoaded(Narrow(runtime) + " lacks an FFX entry point");
		Unload();
		return;
	}
	g_sharpness = FloatSwitch(KYTY_GETENV("KYTY_FSR_SHARPNESS"), 0.3f, 0.0f, 1.0f);
	const char* log = KYTY_GETENV("KYTY_FSR_LOG");
	g_log           = log != nullptr && log[0] == '1';
	std::printf("FSR: runtime %s (%s)\n", Narrow(runtime).c_str(), runtime_signer.c_str());
	std::fflush(stdout);
#endif
}

bool Loaded() {
	return g_module != nullptr;
}

void Init(const GraphicContext& graphics, PFN_vkGetDeviceProcAddr get_device_proc_addr) {
	if (g_module == nullptr) {
		return;
	}
	std::printf("FSR: starting AMD's FSR\n");
	const Common::FaultGuard::Watch watch("FSR start");
	g_device.vkDevice         = static_cast<VkDevice>(graphics.device);
	g_device.vkPhysicalDevice = static_cast<VkPhysicalDevice>(graphics.physical_device);
	g_device.vkDeviceProcAddr = get_device_proc_addr;
	if (g_log) {
		// AMD's messages of every effect at the verbose level (a test).
		ffxConfigureDescGlobalDebug debug {};
		debug.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
		debug.effectId    = FFX_API_EFFECT_ID_UPSCALE;
		debug.fpMessage   = &Message;
		debug.debugLevel  = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_VERBOSE;
		if (const auto result = g_guard("configure", g_api.configure, nullptr, &debug.header); result != FFX_API_RETURN_OK) {
			std::printf("FSR: global debug level not taken (%u)\n", static_cast<uint32_t>(result));
		}
	}
	// The upscaler versions AMD's runtime offers for this device (FSR 4 only where it runs).
	uint64_t                count = 0;
	ffxQueryDescGetVersions versions {};
	versions.header.type    = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
	versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	versions.device         = &g_device;
	versions.outputCount    = &count;
	auto result             = g_guard("query", g_api.query, nullptr, &versions.header);
	if (result != FFX_API_RETURN_OK || count == 0) {
		NotLoaded("AMD's runtime offers no upscaler for this device (" + std::to_string(result) + ")");
		Unload();
		return;
	}
	count = std::min<uint64_t>(count, 16);
	std::vector<uint64_t>    ids(count);
	std::vector<const char*> names(count);
	versions.versionIds   = ids.data();
	versions.versionNames = names.data();
	result                = g_guard("query", g_api.query, nullptr, &versions.header);
	if (result != FFX_API_RETURN_OK) {
		NotLoaded("AMD's runtime did not list its upscalers (" + std::to_string(result) + ")");
		Unload();
		return;
	}
	std::string list;
	for (uint64_t i = 0; i < count; i++) {
		list += (i == 0 ? "" : ", ") + std::string(names[i] != nullptr ? names[i] : "?");
	}
	std::printf("FSR: upscalers on this device: %s\n", list.c_str());
	// KYTY_FSR_VERSION=4 or 3 (a test): the first version with that major number (AMD lists the
	// newest first), else AMD's choice. AMD's names are bare numbers ("4.1.2", "3.1.6").
	if (const char* wanted = KYTY_GETENV("KYTY_FSR_VERSION");
	    wanted != nullptr && (wanted[0] == '3' || wanted[0] == '4')) {
		const char major = wanted[0];
		for (uint64_t i = 0; i < count && g_override_id == 0; i++) {
			if (VersionHasMajor(names[i], major)) {
				g_override_id = ids[i];
				std::printf("FSR: KYTY_FSR_VERSION=%c: %s\n", major, names[i]);
			}
		}
		if (g_override_id == 0) {
			std::printf("FSR: KYTY_FSR_VERSION=%c: this device has no FSR %c; AMD's runtime chooses\n", major,
			            major);
		}
	}
	std::printf("FSR: on, sharpness %.2f\n", static_cast<double>(g_sharpness));
	std::fflush(stdout);
	g_active = true;
}

void Shutdown() {
	{
		std::scoped_lock lock(g_contexts_mutex);
		for (Context* context: g_contexts) {
			if (g_api.destroy != nullptr && context->ffx != nullptr) {
				g_guard("destroy", g_api.destroy, &context->ffx, nullptr);
			}
			delete context;
		}
		g_contexts.clear();
	}
	Unload();
}

bool Active() {
	return g_active;
}

Context* Create(uint32_t render_width, uint32_t render_height, uint32_t output_width,
                uint32_t output_height, bool reverse_depth, bool auto_exposure) {
	if (!g_active) {
		return nullptr;
	}
	auto* context          = new Context {};
	context->output_width  = output_width;
	context->output_height = output_height;
	context->reverse_depth = reverse_depth;
	context->auto_exposure = auto_exposure;
	// The colour is linear HDR before post-processing; the game changes its render size (dynamic
	// resolution), so one context takes every size up to the output.
	context->flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION |
	                 (reverse_depth ? FFX_UPSCALE_ENABLE_DEPTH_INVERTED : 0u) |
	                 (auto_exposure ? FFX_UPSCALE_ENABLE_AUTO_EXPOSURE : 0u) |
	                 (g_log ? FFX_UPSCALE_ENABLE_DEBUG_CHECKING : 0u);
	ffxCreateContextDescUpscale upscale {};
	upscale.header.type    = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	upscale.flags          = context->flags;
	upscale.maxRenderSize  = {output_width, output_height};
	upscale.maxUpscaleSize = {output_width, output_height};
	upscale.fpMessage      = g_log ? &Message : nullptr;
	ffxCreateContextDescUpscaleVersion version {};
	version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
	version.version     = FFX_UPSCALER_VERSION;
	ffxCreateBackendVKDesc backend {};
	backend.header.type   = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
	backend.deviceContext = g_device;
	ffxOverrideVersion override_version {};
	override_version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
	override_version.versionId   = g_override_id;
	const auto chain = [&](bool with_version) {
		upscale.header.pNext = with_version ? &version.header : &backend.header;
		version.header.pNext = &backend.header;
		backend.header.pNext = g_override_id != 0 ? &override_version.header : nullptr;
	};
	chain(true);
	std::printf("FSR: creating %ux%u to %ux%u\n", render_width, render_height, output_width, output_height);
	std::fflush(stdout);
	auto result = g_guard("create", g_api.create, &context->ffx, &upscale.header, nullptr);
	if (result == FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE ||
	    result == FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE) {
		// An older provider that does not know the version descriptor.
		context->ffx = nullptr;
		chain(false);
		result = g_guard("create", g_api.create, &context->ffx, &upscale.header, nullptr);
	}
	if (result != FFX_API_RETURN_OK || context->ffx == nullptr) {
		std::printf("WARNING: FSR: creating a context for %ux%u failed (%u); the upscale stays linear.\n",
		            output_width, output_height, static_cast<uint32_t>(result));
		std::fflush(stdout);
		delete context;
		return nullptr;
	}
	ffxQueryGetProviderVersion provider {};
	provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
	if (g_guard("query", g_api.query, &context->ffx, &provider.header) == FFX_API_RETURN_OK && provider.versionName != nullptr) {
		context->name = provider.versionName;
	} else {
		context->name = "FSR";
	}
	{
		std::scoped_lock lock(g_contexts_mutex);
		g_contexts.push_back(context);
	}
	std::printf("FSR: context %s %ux%u -> %ux%u\n", context->name.c_str(), render_width, render_height,
	            output_width, output_height);
	std::printf("FSR: context flags 0x%x, render sizes up to %ux%u, sharpness %.2f%s\n", context->flags,
	            output_width, output_height, static_cast<double>(g_sharpness),
	            g_override_id != 0 ? ", version chosen by KYTY_FSR_VERSION" : "");
	std::fflush(stdout);
	return context;
}

bool Takes(const Context* context, uint32_t output_width, uint32_t output_height, bool reverse_depth,
           bool auto_exposure) {
	return context != nullptr && context->output_width == output_width &&
	       context->output_height == output_height && context->reverse_depth == reverse_depth &&
	       context->auto_exposure == auto_exposure;
}

bool Dispatch(vk::CommandBuffer command, Context* context, const Frame& frame, const Inputs& inputs,
              bool reset) {
	if (!g_active || context == nullptr || context->ffx == nullptr) {
		return false;
	}
	for (const Image* image: {&inputs.color, &inputs.depth, &inputs.motion, &inputs.output, inputs.exposure}) {
		if (image != nullptr && (image->image == VK_NULL_HANDLE ||
		                         ffxApiGetSurfaceFormatVK(image->format) == FFX_API_SURFACE_FORMAT_UNKNOWN)) {
			Warn("an input has no image or a format AMD's runtime does not take", static_cast<uint32_t>(image->format));
			return false;
		}
	}
	// The host time between requests (the game's frame time), 1..100 ms.
	using Clock                = std::chrono::steady_clock;
	static Clock::time_point last;
	const auto               now = Clock::now();
	float frame_ms = last == Clock::time_point {} ? 16.7f
	                                               : std::chrono::duration<float, std::milli>(now - last).count();
	last     = now;
	frame_ms = std::clamp(frame_ms, 1.0f, 100.0f);
	static const float fov       = FloatSwitch(KYTY_GETENV("KYTY_FSR_FOV"), 1.0f, 0.1f, 3.0f);
	static const bool  keep_near = KYTY_GETENV("KYTY_FSR_NEARFAR") != nullptr &&
	                              std::strcmp(KYTY_GETENV("KYTY_FSR_NEARFAR"), "keep") == 0;

	// Every field not set here stays zero (also the reactive and transparency masks: the game has none).
	ffxDispatchDescUpscale dispatch {};
	std::memset(&dispatch, 0, sizeof(dispatch));
	dispatch.header.type   = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
	dispatch.commandList   = static_cast<VkCommandBuffer>(command);
	dispatch.color         = Resource(inputs.color, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
	// A depth target only when it is one (see FrameGen::PrepareShown).
	dispatch.depth         = Resource(inputs.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ,
	                                  inputs.depth.depth
	                                      ? FFX_API_RESOURCE_USAGE_DEPTHTARGET |
	                                            (inputs.depth.stencil ? FFX_API_RESOURCE_USAGE_STENCILTARGET : 0u)
	                                      : FFX_API_RESOURCE_USAGE_READ_ONLY);
	dispatch.motionVectors = Resource(inputs.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
	if (inputs.exposure != nullptr) {
		dispatch.exposure = Resource(*inputs.exposure, FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY);
	}
	dispatch.output            = Resource(inputs.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, FFX_API_RESOURCE_USAGE_UAV);
	dispatch.jitterOffset      = {frame.jitter[0], frame.jitter[1]};
	dispatch.motionVectorScale = {frame.motion_scale[0], frame.motion_scale[1]};
	dispatch.renderSize        = {frame.width, frame.height};
	dispatch.upscaleSize       = {inputs.output.width, inputs.output.height};
	dispatch.enableSharpening  = g_sharpness > 0.0f;
	dispatch.sharpness         = g_sharpness;
	dispatch.frameTimeDelta    = frame_ms;
	dispatch.preExposure       = frame.pre_exposure > 0.0f ? frame.pre_exposure : 1.0f;
	dispatch.reset             = reset || context->first;
	// For a reversed depth AMD's samples pass near and far swapped.
	const bool swap                  = frame.reverse_depth && !keep_near;
	dispatch.cameraNear              = swap ? frame.far_plane : frame.near_plane;
	dispatch.cameraFar               = swap ? frame.near_plane : frame.far_plane;
	dispatch.cameraFovAngleVertical  = fov;
	dispatch.viewSpaceToMetersFactor = 1.0f;
	dispatch.flags                   = 0;
	if (const auto result = g_guard("dispatch", g_api.dispatch, &context->ffx, &dispatch.header); result != FFX_API_RETURN_OK) {
		Warn("the upscale was refused", static_cast<uint32_t>(result));
		return false;
	}
	context->first = false;
	return true;
}

void Release(Context* context) {
	if (context == nullptr) {
		return;
	}
	{
		std::scoped_lock lock(g_contexts_mutex);
		const auto found = std::find(g_contexts.begin(), g_contexts.end(), context);
		if (found == g_contexts.end()) {
			return; // Shutdown destroyed it already
		}
		g_contexts.erase(found);
	}
	if (g_api.destroy != nullptr && context->ffx != nullptr) {
		g_guard("destroy", g_api.destroy, &context->ffx, nullptr);
	}
	delete context;
}

const char* Name(const Context* context) {
	return context != nullptr ? context->name.c_str() : "FSR";
}

bool IsFsr4(const Context* context) {
	// The provider's name, e.g. "4.1.2" (AMD's form) or "FSR 4.1.2".
	return context != nullptr &&
	       (context->name.find("FSR 4") != std::string::npos || context->name.rfind("4.", 0) == 0);
}

bool VersionHasMajor(const char* version_name, char major) {
	if (version_name == nullptr) {
		return false;
	}
	const char* number = version_name;
	if (std::strncmp(number, "FSR", 3) == 0) {
		number += 3;
		if (*number == ' ') {
			number++;
		}
	}
	// "3.1.6", "3", "3 *": the major number alone, not the start of "30.1".
	return number[0] == major && (number[1] == '.' || number[1] == '\0' || number[1] == ' ');
}

} // namespace Libs::Graphics::Fsr
