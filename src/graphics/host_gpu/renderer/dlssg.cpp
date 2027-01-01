// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/dlssg.h"

#include "common/faultGuard.h"
#include "common/switches.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/debug.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <vulkan/vulkan_win32.h>
#endif

// NVIDIA Streamline 2.14.16 MIT headers (3rdparty/Streamline/include/).
// Loaded dynamically from sl.interposer.dll at run time; never linked.
#include <sl.h>
#include <sl_consts.h>
#include <sl_core_api.h>
#include <sl_core_types.h>
#include <sl_dlss_g.h>
#include <sl_helpers.h>
#include <sl_helpers_vk.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
#include <sl_result.h>

namespace Libs::Graphics::Dlssg {

namespace {

using Clock = std::chrono::steady_clock;

// Streamline core API function pointers resolved via GetProcAddress on sl.interposer.dll.
using PFun_slInit                   = sl::Result (*)(const sl::Preferences&, uint64_t);
using PFun_slShutdown               = sl::Result (*)();
using PFun_slIsFeatureSupported     = sl::Result (*)(sl::Feature, const sl::AdapterInfo&);
using PFun_slGetFeatureRequirements = sl::Result (*)(sl::Feature, sl::FeatureRequirements&);
using PFun_slGetFeatureFunction     = sl::Result (*)(sl::Feature, const char*, void*&);
using PFun_slSetVulkanInfo          = sl::Result (*)(const sl::VulkanInfo&);
using PFun_slGetNewFrameToken       = sl::Result (*)(sl::FrameToken*&, const uint32_t*);
using PFun_slSetConstants           = sl::Result (*)(const sl::Constants&, const sl::FrameToken&,
                                                     const sl::ViewportHandle&);
using PFun_slSetTagForFrame         = sl::Result (*)(const sl::FrameToken&,
                                                     const sl::ViewportHandle&,
                                                     const sl::ResourceTag*, uint32_t,
                                                     sl::CommandBuffer*);

#ifdef _WIN32
HMODULE g_sl_module       = nullptr;
HMODULE g_unlocker_module = nullptr;
#endif

// Core Streamline functions.
PFun_slInit                   g_slInit                   = nullptr;
PFun_slShutdown               g_slShutdown               = nullptr;
PFun_slIsFeatureSupported     g_slIsFeatureSupported     = nullptr;
PFun_slGetFeatureRequirements g_slGetFeatureRequirements = nullptr;
PFun_slGetFeatureFunction     g_slGetFeatureFunction     = nullptr;
PFun_slSetVulkanInfo          g_slSetVulkanInfo          = nullptr;
PFun_slGetNewFrameToken       g_slGetNewFrameToken       = nullptr;
PFun_slSetConstants           g_slSetConstants           = nullptr;
PFun_slSetTagForFrame         g_slSetTagForFrame         = nullptr;

// Feature functions resolved via slGetFeatureFunction after slSetVulkanInfo.
PFun_slDLSSGSetOptions*  g_slDLSSGSetOptions  = nullptr;
PFun_slDLSSGGetState*    g_slDLSSGGetState    = nullptr;
PFun_slReflexSetOptions* g_slReflexSetOptions = nullptr;
PFun_slReflexSleep*      g_slReflexSleep      = nullptr;
PFun_slReflexGetState*   g_slReflexGetState   = nullptr;
PFun_slPCLSetMarker*     g_slPCLSetMarker     = nullptr;

// Vulkan swapchain proxy functions from sl.interposer.dll's vkGetDeviceProcAddr.
PFN_vkGetDeviceProcAddr     g_sl_vkGetDeviceProcAddr   = nullptr;
PFN_vkCreateSwapchainKHR    g_sl_create_swapchain      = nullptr;
PFN_vkDestroySwapchainKHR   g_sl_destroy_swapchain     = nullptr;
PFN_vkGetSwapchainImagesKHR g_sl_get_swapchain_images  = nullptr;
PFN_vkAcquireNextImageKHR   g_sl_acquire_next_image    = nullptr;
PFN_vkQueuePresentKHR       g_sl_queue_present         = nullptr;

bool                  g_loaded        = false;
bool                  g_sl_inited     = false;
bool                  g_active        = false;
bool                  g_dlssg_enabled = false; // true = DLSS-G + Reflex; false = Reflex-only
bool                  g_log_enabled   = false;
bool                  g_on_logged     = false;
std::atomic<bool>     g_reflex_active {false};
std::atomic<uint32_t> g_sleep_inflight {0};
// Reflex without frame generation: a swapchain exists that has been given the Reflex mode (see ApplyReflexMode),
// and no wait is running already. Only then does the game's thread wait in slReflexSleep.
std::atomic<bool>     g_reflex_swapchain_ready {false};
std::atomic<bool>     g_reflex_sleep_busy {false};
Common::Mutex         g_reflex_api_mutex;

GraphicContext* g_graphics = nullptr;
VkDevice        g_device   = VK_NULL_HANDLE;

// Cached Vulkan requirements from slGetFeatureRequirements.
std::vector<std::string> g_inst_ext_storage;
std::vector<const char*> g_inst_ext_ptrs;
std::vector<std::string> g_dev_ext_storage;
std::vector<const char*> g_dev_ext_ptrs;
uint32_t                 g_req_graphics_queues     = 0;
uint32_t                 g_req_compute_queues      = 0;
uint32_t                 g_req_optical_flow_queues = 0;

// Frame state synchronized between guest submit, Thread_Gpu (Prepare), and Thread_Present (Present).
struct PssrFrameEntry {
	sl::FrameToken* token = nullptr;
	PrepareFrame    frame {};
};

Common::Mutex              g_state_mutex;
sl::ViewportHandle         g_viewport {0};
uint32_t                   g_frame_index     = 1;
sl::FrameToken*            g_sim_token       = nullptr; // token of the currently simulating guest frame
sl::FrameToken*            g_gpu_token       = nullptr; // token of the frame Thread_Gpu is recording
bool                       g_gpu_render_open = false;
std::deque<sl::FrameToken*> g_gpu_token_queue;
std::deque<PssrFrameEntry> g_pssr_frames;
bool                       g_dlssg_on_last   = false;
thread_local sl::FrameToken* t_present_token = nullptr;

// Optional HUD-less & UI overlay resources set in Swapchain::RecordPresentCommands.
bool       g_has_hudless    = false;
Resource   g_hudless_res {};
bool       g_has_ui         = false;
Resource   g_ui_res {};
vk::Rect2D g_target_rect {};
uint32_t   g_swapchain_w    = 0;
uint32_t   g_swapchain_h    = 0;

// Per-second diagnostics (KYTY_DLSSG_LOG=1).
Clock::time_point g_log_window_tp {};
uint64_t          g_log_real_frames       = 0;
uint64_t          g_log_generated_frames  = 0;
uint64_t          g_log_presented_frames  = 0;

bool LogEnabled() {
	static const bool on = [] {
		const char* text = KYTY_GETENV("KYTY_DLSSG_LOG");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return on;
}

const char* EnvDir() {
	const char* text = KYTY_GETENV("KYTY_DLSSG_DIR");
	if (text != nullptr && text[0] != '\0') {
		return text;
	}
	// Fallback to KYTY_DLSS_DIR so users can keep all NVIDIA DLLs in one `dlss` folder.
	const char* dlss_dir = KYTY_GETENV("KYTY_DLSS_DIR");
	return (dlss_dir != nullptr && dlss_dir[0] != '\0') ? dlss_dir : nullptr;
}

const char* EnvUnlocker() {
	const char* text = KYTY_GETENV("KYTY_DLSSG_UNLOCKER");
	return (text != nullptr && text[0] != '\0') ? text : nullptr;
}

bool AmdFrameGenEnvSet() {
	const char* text = KYTY_GETENV("KYTY_FRAMEGEN_DIR");
	return text != nullptr && text[0] != '\0';
}

std::string DlssgStatusName(sl::DLSSGStatus status) {
	if (status == sl::DLSSGStatus::eOk) {
		return "eOk";
	}
	const uint32_t bits = static_cast<uint32_t>(status);
	std::string    out;
	auto add = [&](sl::DLSSGStatus flag, const char* name) {
		if ((bits & static_cast<uint32_t>(flag)) != 0) {
			if (!out.empty()) {
				out += '|';
			}
			out += name;
		}
	};
	add(sl::DLSSGStatus::eFailResolutionTooLow, "eFailResolutionTooLow");
	add(sl::DLSSGStatus::eFailReflexNotDetectedAtRuntime, "eFailReflexNotDetectedAtRuntime");
	add(sl::DLSSGStatus::eFailHDRFormatNotSupported, "eFailHDRFormatNotSupported");
	add(sl::DLSSGStatus::eFailCommonConstantsInvalid, "eFailCommonConstantsInvalid");
	add(sl::DLSSGStatus::eFailGetCurrentBackBufferIndexNotCalled, "eFailGetCurrentBackBufferIndexNotCalled");
	if (out.empty()) {
		char buf[32];
		std::snprintf(buf, sizeof(buf), "0x%x", bits);
		return buf;
	}
	return out;
}

void StreamlineLogCallback(sl::LogType type, const char* msg) {
	if (!g_log_enabled || msg == nullptr) {
		return;
	}
	const char* tag = "INFO";
	if (type == sl::LogType::eWarn) {
		tag = "WARN";
	} else if (type == sl::LogType::eError) {
		tag = "ERROR";
	}
	std::printf("DLSSG [SL %s]: %s", tag, msg);
	const size_t len = std::strlen(msg);
	if (len == 0 || msg[len - 1] != '\n') {
		std::printf("\n");
	}
	std::fflush(stdout);
}

#ifdef _WIN32
// Runtime-only WinVerifyTrust + NVIDIA signer check (never links wintrust.lib or crypt32.lib).
bool VerifyNvidiaSignature(const std::filesystem::path& file_path, std::string& out_why) {
	struct TrustApi {
		using VerifyFn   = LONG(WINAPI*)(HWND, GUID*, LPVOID);
		using ProviderFn = CRYPT_PROVIDER_DATA*(WINAPI*)(HANDLE);
		using SignerFn   = CRYPT_PROVIDER_SGNR*(WINAPI*)(CRYPT_PROVIDER_DATA*, DWORD, BOOL, DWORD);
		using NameFn     = DWORD(WINAPI*)(PCCERT_CONTEXT, DWORD, DWORD, void*, LPWSTR, DWORD);
		VerifyFn   verify      = nullptr;
		ProviderFn provider    = nullptr;
		SignerFn   signer      = nullptr;
		NameFn     name_string = nullptr;
	};
	static TrustApi api = [] {
		TrustApi t {};
		HMODULE  wt = LoadLibraryExW(L"wintrust.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		HMODULE  c3 = LoadLibraryExW(L"crypt32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (wt != nullptr && c3 != nullptr) {
			t.verify = reinterpret_cast<TrustApi::VerifyFn>(
			    reinterpret_cast<void*>(GetProcAddress(wt, "WinVerifyTrust")));
			t.provider = reinterpret_cast<TrustApi::ProviderFn>(
			    reinterpret_cast<void*>(GetProcAddress(wt, "WTHelperProvDataFromStateData")));
			t.signer = reinterpret_cast<TrustApi::SignerFn>(
			    reinterpret_cast<void*>(GetProcAddress(wt, "WTHelperGetProvSignerFromChain")));
			t.name_string = reinterpret_cast<TrustApi::NameFn>(
			    reinterpret_cast<void*>(GetProcAddress(c3, "CertGetNameStringW")));
		}
		return t;
	}();

	if (api.verify == nullptr || api.provider == nullptr || api.signer == nullptr ||
	    api.name_string == nullptr) {
		out_why = "Windows signature API unavailable";
		return false;
	}

	const std::wstring wpath = file_path.wstring();
	auto verify_once = [&](DWORD prov_flags, std::wstring& signer_name) -> LONG {
		WINTRUST_FILE_INFO file {};
		file.cbStruct      = sizeof(file);
		file.pcwszFilePath = wpath.c_str();
		WINTRUST_DATA data {};
		data.cbStruct            = sizeof(data);
		data.dwUIChoice          = WTD_UI_NONE;
		data.fdwRevocationChecks = WTD_REVOKE_NONE;
		data.dwUnionChoice       = WTD_CHOICE_FILE;
		data.pFile               = &file;
		data.dwStateAction       = WTD_STATEACTION_VERIFY;
		data.dwProvFlags         = prov_flags;
		GUID       action        = WINTRUST_ACTION_GENERIC_VERIFY_V2;
		const LONG status        = api.verify(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
		signer_name.clear();
		if (status == ERROR_SUCCESS) {
			if (CRYPT_PROVIDER_DATA* prov = api.provider(data.hWVTStateData); prov != nullptr) {
				CRYPT_PROVIDER_SGNR* sgnr = api.signer(prov, 0, FALSE, 0);
				if (sgnr != nullptr && sgnr->csCertChain != 0 && sgnr->pasCertChain != nullptr &&
				    sgnr->pasCertChain[0].pCert != nullptr) {
					wchar_t buf[256] {};
					api.name_string(sgnr->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0,
					                nullptr, buf, 256);
					signer_name = buf;
				}
			}
		}
		data.dwStateAction = WTD_STATEACTION_CLOSE;
		api.verify(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
		return status;
	};

	std::wstring signer_name;
	LONG         status = verify_once(WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE, signer_name);
	if (status == CERT_E_UNTRUSTEDROOT || status == CERT_E_CHAINING ||
	    status == TRUST_E_TIME_STAMP || status == CERT_E_EXPIRED) {
		status = verify_once(WTD_REVOCATION_CHECK_NONE, signer_name);
	}
	if (status != ERROR_SUCCESS) {
		char buf[96];
		std::snprintf(buf, sizeof(buf), "signature invalid for %s (0x%08lx)",
		              file_path.filename().string().c_str(), static_cast<unsigned long>(status));
		out_why = buf;
		return false;
	}
	if (signer_name.find(L"NVIDIA") == std::wstring::npos) {
		out_why = "DLL " + file_path.filename().string() + " is not signed by NVIDIA";
		return false;
	}
	return true;
}
#endif

void AddUniqueExt(std::vector<std::string>& storage, std::vector<const char*>& ptrs,
                  const char* name, bool skip_bda) {
	if (name == nullptr || name[0] == '\0') {
		return;
	}
	if (skip_bda && std::strcmp(name, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0) {
		// Kyty enables Vulkan 1.2 core bufferDeviceAddress; adding the EXT name conflicts on some drivers.
		return;
	}
	for (const auto& existing: storage) {
		if (existing == name) {
			return;
		}
	}
	storage.emplace_back(name);
	ptrs.clear();
	ptrs.reserve(storage.size());
	for (const auto& s: storage) {
		ptrs.push_back(s.c_str());
	}
}

void FillSlResource(const Resource& src, sl::Resource& dst) {
	dst = sl::Resource(sl::ResourceType::eTex2d, static_cast<void*>(src.image),
	                   static_cast<void*>(src.memory), static_cast<void*>(src.view),
	                   static_cast<uint32_t>(src.layout));
	dst.width        = src.width;
	dst.height       = src.height;
	dst.nativeFormat = static_cast<uint32_t>(src.format);
	dst.mipLevels    = src.mip_levels;
	dst.arrayLayers  = src.array_layers;
	dst.flags        = 0;
	dst.usage        = static_cast<uint32_t>(src.usage);
}

sl::FrameToken* AllocFrameTokenLocked() {
	if (g_slGetNewFrameToken == nullptr) {
		return nullptr;
	}
	sl::FrameToken* token = nullptr;
	const uint32_t  idx   = g_frame_index++;
	if (g_slGetNewFrameToken(token, &idx) != sl::Result::eOk) {
		return nullptr;
	}
	return token;
}

void UnloadModules() {
#ifdef _WIN32
	if (g_sl_module != nullptr) {
		FreeLibrary(g_sl_module);
		g_sl_module = nullptr;
	}
	// Note: do NOT FreeLibrary g_unlocker_module during normal shutdown; unlocker hooks remain
	// attached to process-lifetime driver DLLs.
#endif
	g_slInit                   = nullptr;
	g_slShutdown               = nullptr;
	g_slIsFeatureSupported     = nullptr;
	g_slGetFeatureRequirements = nullptr;
	g_slGetFeatureFunction     = nullptr;
	g_slSetVulkanInfo          = nullptr;
	g_slGetNewFrameToken       = nullptr;
	g_slSetConstants           = nullptr;
	g_slSetTagForFrame         = nullptr;
	g_slDLSSGSetOptions        = nullptr;
	g_slDLSSGGetState          = nullptr;
	g_slReflexSetOptions       = nullptr;
	g_slReflexSleep            = nullptr;
	g_slReflexGetState         = nullptr;
	g_slPCLSetMarker           = nullptr;
	g_sl_vkGetDeviceProcAddr   = nullptr;
	g_sl_create_swapchain      = nullptr;
	g_sl_destroy_swapchain     = nullptr;
	g_sl_get_swapchain_images  = nullptr;
	g_sl_acquire_next_image    = nullptr;
	g_sl_queue_present         = nullptr;
	g_loaded                   = false;
	g_sl_inited                = false;
	g_active                   = false;
	g_dlssg_enabled            = false;
	g_reflex_active.store(false, std::memory_order_release);
}

} // namespace

bool Requested() {
	static const bool on = [] {
		const char* text = KYTY_GETENV("KYTY_DLSSG");
		return text != nullptr && text[0] == '1' && text[1] == '\0';
	}();
	return on;
}

bool LowLatencyRequested() {
	static const bool on = [] {
		const char* text = KYTY_GETENV("KYTY_LOW_LATENCY");
		return text != nullptr && text[0] == '1' && text[1] == '\0';
	}();
	return on;
}

// KYTY_REFLEX=0: KYTY_LOW_LATENCY keeps its limit of frames ahead and leaves Reflex out (Streamline is not loaded).
// The launcher sets it since v1.3.7-test5: with Reflex on, the game closed while starting on two RTX 4090 PCs (#50).
static bool ReflexWanted() {
	static const bool on = [] {
		const char* text = KYTY_GETENV("KYTY_REFLEX");
		return text == nullptr || !(text[0] == '0' && text[1] == '\0');
	}();
	return on;
}

bool Load() {
	const bool want_dlssg       = Requested();
	const bool want_reflex_only = !want_dlssg && LowLatencyRequested() && !AmdFrameGenEnvSet() && ReflexWanted();
	if (!want_dlssg && LowLatencyRequested() && !ReflexWanted()) {
		static bool said = false;
		if (!said) {
			said = true;
			std::printf("Reflex: off (KYTY_REFLEX=0); low latency keeps its limit of frames ahead\n");
			std::fflush(stdout);
		}
	}
	if (!want_dlssg && !want_reflex_only) {
		return false;
	}
	if (want_dlssg) {
		g_hud.fg_kind.store(2, std::memory_order_relaxed);
	}
	if (g_loaded) {
		return true;
	}
#ifndef _WIN32
	if (want_dlssg) {
		std::printf("DLSSG: not loaded: NVIDIA Streamline DLSS-G is Windows-only\n");
		std::fflush(stdout);
	}
	return false;
#else
	g_log_enabled   = LogEnabled();
	g_dlssg_enabled = want_dlssg;
	const bool verbose_fail = want_dlssg || g_log_enabled;

	// Optional RTX 20/30 MFG Unlocker (DLSS-G only): must be loaded via LoadLibraryW BEFORE slInit
	// and BEFORE any Vulkan call (mfg_install.md:51-52).
	if (want_dlssg) {
		if (const char* unlocker_env = EnvUnlocker(); unlocker_env != nullptr) {
			const std::filesystem::path unlocker_path(unlocker_env);
			const std::wstring          wide_unlocker = unlocker_path.wstring();
			g_unlocker_module = LoadLibraryW(wide_unlocker.c_str());
			if (g_unlocker_module != nullptr) {
				std::printf("DLSSG: unlocker %s loaded\n", unlocker_env);
				std::fflush(stdout);
			} else {
				std::printf("DLSSG: unlocker %s failed to load (error %lu)\n", unlocker_env,
				            static_cast<unsigned long>(GetLastError()));
				std::fflush(stdout);
			}
		}
	}

	const char* dir_env = EnvDir();
	if (dir_env == nullptr) {
		if (verbose_fail) {
			std::printf("%s: not loaded: KYTY_DLSSG_DIR (and KYTY_DLSS_DIR) is not set\n",
			            want_dlssg ? "DLSSG" : "Reflex");
			std::fflush(stdout);
		}
		g_dlssg_enabled = false;
		return false;
	}

	const std::filesystem::path dir(dir_env);
	static constexpr std::array<const char*, 6> kDlssgDlls {
	    "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll",
	    "sl.reflex.dll",     "sl.pcl.dll",    "nvngx_dlssg.dll",
	};
	static constexpr std::array<const char*, 4> kReflexDlls {
	    "sl.interposer.dll", "sl.common.dll", "sl.reflex.dll", "sl.pcl.dll",
	};
	const char* const* req_dlls   = want_dlssg ? kDlssgDlls.data() : kReflexDlls.data();
	const size_t       req_count  = want_dlssg ? kDlssgDlls.size() : kReflexDlls.size();
	std::error_code    ec;
	for (size_t i = 0; i < req_count; ++i) {
		const char* dll_name = req_dlls[i];
		const auto  path     = dir / dll_name;
		if (!std::filesystem::exists(path, ec)) {
			if (verbose_fail) {
				std::printf("%s: not loaded: missing %s in %s\n",
				            want_dlssg ? "DLSSG" : "Reflex", dll_name, dir.string().c_str());
				std::fflush(stdout);
			}
			g_dlssg_enabled = false;
			return false;
		}
		std::string sig_why;
		if (!VerifyNvidiaSignature(path, sig_why)) {
			if (verbose_fail) {
				std::printf("%s: not loaded: %s\n", want_dlssg ? "DLSSG" : "Reflex",
				            sig_why.c_str());
				std::fflush(stdout);
			}
			g_dlssg_enabled = false;
			return false;
		}
	}

	const std::filesystem::path interposer_path = dir / "sl.interposer.dll";
	const std::wstring          wide_interposer = interposer_path.wstring();
	g_sl_module = LoadLibraryExW(wide_interposer.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (g_sl_module == nullptr) {
		if (verbose_fail) {
			std::printf("%s: not loaded: LoadLibraryExW failed for %s (error %lu)\n",
			            want_dlssg ? "DLSSG" : "Reflex", interposer_path.string().c_str(),
			            static_cast<unsigned long>(GetLastError()));
			std::fflush(stdout);
		}
		g_dlssg_enabled = false;
		return false;
	}

	auto bind = [](auto& fn, const char* name) {
		fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
		    reinterpret_cast<void*>(GetProcAddress(g_sl_module, name)));
		return fn != nullptr;
	};
	if (!bind(g_slInit, "slInit") || !bind(g_slShutdown, "slShutdown") ||
	    !bind(g_slIsFeatureSupported, "slIsFeatureSupported") ||
	    !bind(g_slGetFeatureRequirements, "slGetFeatureRequirements") ||
	    !bind(g_slGetFeatureFunction, "slGetFeatureFunction") ||
	    !bind(g_slSetVulkanInfo, "slSetVulkanInfo") ||
	    !bind(g_slGetNewFrameToken, "slGetNewFrameToken") ||
	    !bind(g_slSetConstants, "slSetConstants") ||
	    !bind(g_slSetTagForFrame, "slSetTagForFrame") ||
	    !bind(g_sl_vkGetDeviceProcAddr, "vkGetDeviceProcAddr")) {
		if (verbose_fail) {
			std::printf("%s: not loaded: missing Streamline entry points in sl.interposer.dll\n",
			            want_dlssg ? "DLSSG" : "Reflex");
			std::fflush(stdout);
		}
		UnloadModules();
		return false;
	}

	const std::wstring wide_dir     = dir.wstring();
	const wchar_t*     plugin_paths = wide_dir.c_str();
	const sl::Feature  dlssg_features[3]  = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
	const sl::Feature  reflex_features[2] = {sl::kFeatureReflex, sl::kFeaturePCL};
	const sl::Feature* features     = want_dlssg ? dlssg_features : reflex_features;
	const uint32_t     num_features = want_dlssg ? 3u : 2u;

	sl::Preferences pref {};
	pref.flags = want_dlssg ? (sl::PreferenceFlags::eUseManualHooking |
	                           sl::PreferenceFlags::eUseFrameBasedResourceTagging |
	                           sl::PreferenceFlags::eDisableCLStateTracking)
	                        : (sl::PreferenceFlags::eUseManualHooking |
	                           sl::PreferenceFlags::eDisableCLStateTracking);
	pref.featuresToLoad     = features;
	pref.numFeaturesToLoad  = num_features;
	pref.pathsToPlugins     = &plugin_paths;
	pref.numPathsToPlugins  = 1;
	pref.renderAPI          = sl::RenderAPI::eVulkan;
	pref.engine             = sl::EngineType::eCustom;
	pref.applicationId      = 231313132u; // NVIDIA Streamline generic custom app ID
	pref.logLevel           = g_log_enabled ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
	pref.logMessageCallback = g_log_enabled ? &StreamlineLogCallback : nullptr;

	const sl::Result init_res = [&] {
		// #41: four of Streamline's files failed to start, and Windows does not say why.
		std::printf("Streamline: starting\n");
		const Common::FaultGuard::Watch watch("Streamline start");
		return g_slInit(pref, sl::kSDKVersion);
	}();
	std::printf("Streamline: %s\n", sl::getResultAsStr(init_res));
	std::fflush(stdout);
	if (init_res != sl::Result::eOk) {
		if (verbose_fail) {
			std::printf("%s: not loaded: slInit failed (%s)\n", want_dlssg ? "DLSSG" : "Reflex",
			            sl::getResultAsStr(init_res));
			std::fflush(stdout);
		}
		UnloadModules();
		return false;
	}
	g_sl_inited = true;

	// Query Vulkan instance/device extension and feature requirements for loaded features.
	g_inst_ext_storage.clear();
	g_inst_ext_ptrs.clear();
	g_dev_ext_storage.clear();
	g_dev_ext_ptrs.clear();
	g_req_graphics_queues     = 0;
	g_req_compute_queues      = 0;
	g_req_optical_flow_queues = 0;

	for (uint32_t fi = 0; fi < num_features; ++fi) {
		sl::FeatureRequirements req {};
		if (g_slGetFeatureRequirements(features[fi], req) == sl::Result::eOk) {
			for (uint32_t i = 0; i < req.vkNumInstanceExtensions; ++i) {
				AddUniqueExt(g_inst_ext_storage, g_inst_ext_ptrs, req.vkInstanceExtensions[i], false);
			}
			for (uint32_t i = 0; i < req.vkNumDeviceExtensions; ++i) {
				AddUniqueExt(g_dev_ext_storage, g_dev_ext_ptrs, req.vkDeviceExtensions[i], true);
			}
			g_req_graphics_queues     += req.vkNumGraphicsQueuesRequired;
			g_req_compute_queues      += req.vkNumComputeQueuesRequired;
			g_req_optical_flow_queues += req.vkNumOpticalFlowQueuesRequired;
		}
	}

	if (want_dlssg || g_log_enabled) {
		std::printf("%s: Streamline asks for %u graphics, %u compute, %u optical-flow queues\n",
		            want_dlssg ? "DLSSG" : "Reflex", g_req_graphics_queues, g_req_compute_queues,
		            g_req_optical_flow_queues);
		std::fflush(stdout);
	}
	g_loaded = true;
	return true;
#endif
}

uint32_t GraphicsQueuesRequired() {
	return g_loaded ? g_req_graphics_queues : 0;
}

uint32_t ComputeQueuesRequired() {
	return g_loaded ? g_req_compute_queues : 0;
}

uint32_t OpticalFlowQueuesRequired() {
	return g_loaded ? g_req_optical_flow_queues : 0;
}

bool Loaded() {
	return g_loaded;
}

#ifdef _WIN32
namespace {
// Streamline's instance hooks call through tables it fills in slSetVulkanInfo (manual hooking):
// before Init has succeeded they call a null pointer (crash at startup, 2026-12-10).
PFN_vkVoidFunction SlInstanceProc(VkInstance instance, const char* name) {
	if (!g_active || g_sl_module == nullptr || instance == VK_NULL_HANDLE) {
		return nullptr;
	}
	auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
	    reinterpret_cast<void*>(GetProcAddress(g_sl_module, "vkGetInstanceProcAddr")));
	return gipa != nullptr ? gipa(instance, name) : nullptr;
}
VkSurfaceKHR g_sl_surface = VK_NULL_HANDLE; // The surface Streamline created, if any.

// A fault inside Streamline's hook falls back to the SDL surface instead of ending the game.
VkResult GuardedCreateSurface(PFN_vkCreateWin32SurfaceKHR create, VkInstance instance,
                              const VkWin32SurfaceCreateInfoKHR* info, VkSurfaceKHR* out_surface) {
	__try {
		return create(instance, info, nullptr, out_surface);
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
}
} // namespace
#endif

bool CreateSurface(VkInstance instance, void* hwnd, VkSurfaceKHR* out_surface) {
#ifdef _WIN32
	auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(SlInstanceProc(instance, "vkCreateWin32SurfaceKHR"));
	if (create == nullptr || hwnd == nullptr) {
		return false;
	}
	VkWin32SurfaceCreateInfoKHR info {};
	info.sType     = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
	info.hinstance = GetModuleHandleW(nullptr);
	info.hwnd      = static_cast<HWND>(hwnd);
	const VkResult res = GuardedCreateSurface(create, instance, &info, out_surface);
	if (g_dlssg_enabled || g_log_enabled) {
		std::printf("%s: window surface through Streamline: %d\n",
		            g_dlssg_enabled ? "DLSSG" : "Reflex", static_cast<int>(res));
		std::fflush(stdout);
	}
	if (res != VK_SUCCESS) {
		return false;
	}
	g_sl_surface = *out_surface;
	return true;
#else
	(void)instance; (void)hwnd; (void)out_surface;
	return false;
#endif
}

bool DestroySurface(VkInstance instance, VkSurfaceKHR surface) {
#ifdef _WIN32
	// Only the surface Streamline made goes back through it; SDL's goes the native way.
	if (surface == VK_NULL_HANDLE || surface != g_sl_surface) {
		return false;
	}
	auto destroy = reinterpret_cast<PFN_vkDestroySurfaceKHR>(SlInstanceProc(instance, "vkDestroySurfaceKHR"));
	if (destroy == nullptr) {
		return false;
	}
	destroy(instance, surface, nullptr);
	g_sl_surface = VK_NULL_HANDLE;
	return true;
#else
	(void)instance; (void)surface;
	return false;
#endif
}

bool Active() {
	return g_active;
}

bool FrameGenActive() {
	return g_active && g_dlssg_enabled;
}

bool ReflexActive() {
	return g_reflex_active.load(std::memory_order_acquire);
}

const std::vector<const char*>& InstanceExtensions() {
	return g_inst_ext_ptrs;
}

const std::vector<const char*>& DeviceExtensions() {
	return g_dev_ext_ptrs;
}

void EnableDeviceFeatures(const vk::PhysicalDeviceVulkan12Features& supported12,
                          const vk::PhysicalDeviceVulkan13Features& supported13,
                          vk::PhysicalDeviceVulkan12Features&       features12,
                          vk::PhysicalDeviceVulkan13Features&       features13) {
	if (!g_loaded) {
		return;
	}
	// Streamline reports required Vulkan 1.2/1.3 features via sl::FeatureRequirements::vkFeatures12/13.
	// Enable the standard features Streamline DLSS-G / Reflex / PCL rely on whenever supported.
	if (supported12.timelineSemaphore == VK_TRUE) {
		features12.timelineSemaphore = VK_TRUE;
	}
	if (supported12.bufferDeviceAddress == VK_TRUE) {
		features12.bufferDeviceAddress = VK_TRUE;
	}
	if (supported12.descriptorIndexing == VK_TRUE) {
		features12.descriptorIndexing = VK_TRUE;
	}
	if (supported12.hostQueryReset == VK_TRUE) {
		features12.hostQueryReset = VK_TRUE;
	}
	if (supported12.vulkanMemoryModel == VK_TRUE) {
		features12.vulkanMemoryModel = VK_TRUE;
	}
	if (supported12.vulkanMemoryModelDeviceScope == VK_TRUE) {
		features12.vulkanMemoryModelDeviceScope = VK_TRUE;
	}
	if (supported13.synchronization2 == VK_TRUE) {
		features13.synchronization2 = VK_TRUE;
	}
	if (supported13.dynamicRendering == VK_TRUE) {
		features13.dynamicRendering = VK_TRUE;
	}
}

bool CheckAdapter(vk::PhysicalDevice physical_device) {
	if (!g_loaded || g_slIsFeatureSupported == nullptr) {
		return false;
	}
	sl::AdapterInfo adapter {};
	adapter.vkPhysicalDevice = static_cast<VkPhysicalDevice>(physical_device);

	const sl::Feature feature = g_dlssg_enabled ? sl::kFeatureDLSS_G : sl::kFeatureReflex;
	const sl::Result  res     = g_slIsFeatureSupported(feature, adapter);
	if (res == sl::Result::eOk) {
		return true;
	}

	if (g_dlssg_enabled) {
		const char* reason = sl::getResultAsStr(res);
		switch (res) {
			case sl::Result::eErrorDriverOutOfDate:
				reason = "driver too old (update NVIDIA driver)";
				break;
			case sl::Result::eErrorOSOutOfDate:
				reason = "Windows version too old (Windows 10 2004+ with HAGS required)";
				break;
			case sl::Result::eErrorOSDisabledHWS:
				reason = "Hardware-Accelerated GPU Scheduling (HAGS) is disabled in Windows";
				break;
			case sl::Result::eErrorAdapterNotSupported:
			case sl::Result::eErrorNoSupportedAdapterFound:
			case sl::Result::eErrorFeatureFailedToLoad:
				reason = "GPU not supported (RTX 40/50 required; RTX 20/30 need the unlocker via KYTY_DLSSG_UNLOCKER)";
				break;
			case sl::Result::eErrorFeatureMissing:
				reason = "feature plugin missing (sl.dlss_g.dll / nvngx_dlssg.dll)";
				break;
			default: break;
		}
		std::printf("DLSSG: not loaded: %s (%s)\n", reason, sl::getResultAsStr(res));
		std::fflush(stdout);
	} else if (g_log_enabled) {
		std::printf("Reflex: not loaded: adapter unsupported (%s)\n", sl::getResultAsStr(res));
		std::fflush(stdout);
	}
	Shutdown();
	return false;
}

// Reflex Low Latency + Boost: this emulator is CPU-bound on Thread_Gpu (~25-28 ms/frame) while GPU work is ~10-16 ms,
// so Boost keeps GPU clocks up across CPU-bound idle gaps and shortens GPU/DLSS-G tail latency. useMarkersToOptimize
// stays false to avoid oscillation from async Thread_Gpu jitter; frameLimitUs=0 defers pacing to VideoOut /
// KYTY_DEBUG_FRAME_LIMIT_MS.
// On Vulkan the mode belongs to the swapchain (VK_NV_low_latency2): Streamline 2.14.16 hands it to the swapchain that
// exists at the call and does nothing when there is none (sl.chi/vknvll2.cpp, setSleepMode). So it has to be given
// again to every new swapchain; given only before the first one, as until v1.3.7-test4, it never reached the driver.
static sl::Result ApplyReflexMode() {
	if (g_slReflexSetOptions == nullptr) {
		return sl::Result::eErrorMissingOrInvalidAPI;
	}
	Common::LockGuard api_lock(g_reflex_api_mutex);
	sl::ReflexOptions reflex_opts {};
	reflex_opts.mode                 = sl::ReflexMode::eLowLatencyWithBoost;
	reflex_opts.frameLimitUs         = 0;
	reflex_opts.useMarkersToOptimize = false;
	return g_slReflexSetOptions(reflex_opts);
}

bool Init(GraphicContext& graphics, const QueuePlan& queues) {
	if (!g_loaded || g_slSetVulkanInfo == nullptr || g_sl_vkGetDeviceProcAddr == nullptr) {
		return false;
	}
	if (!queues.valid) {
		if (g_dlssg_enabled || g_log_enabled) {
			std::printf("%s: not loaded: the device has no free queues for Streamline\n",
			            g_dlssg_enabled ? "DLSSG" : "Reflex");
			std::fflush(stdout);
		}
		Shutdown();
		return false;
	}
	g_graphics = &graphics;
	g_device   = static_cast<VkDevice>(graphics.device);

	sl::VulkanInfo vk_info {};
	vk_info.device                = g_device;
	vk_info.instance              = static_cast<VkInstance>(graphics.instance);
	vk_info.physicalDevice        = static_cast<VkPhysicalDevice>(graphics.physical_device);
	vk_info.graphicsQueueFamily   = graphics.queue_family;
	vk_info.graphicsQueueIndex    = queues.graphics_index; // after the game's own queues
	vk_info.graphicsQueueCreateFlags = 0;
	vk_info.computeQueueFamily    = queues.compute_family;
	vk_info.computeQueueIndex     = queues.compute_index;
	vk_info.computeQueueCreateFlags = 0;
	if (queues.native_optical_flow && queues.optical_flow_family != static_cast<uint32_t>(-1)) {
		vk_info.opticalFlowQueueFamily    = queues.optical_flow_family;
		vk_info.opticalFlowQueueIndex     = queues.optical_flow_index;
		vk_info.useNativeOpticalFlowMode  = true;
	} else {
		vk_info.opticalFlowQueueFamily    = UINT32_MAX;
		vk_info.opticalFlowQueueIndex     = UINT32_MAX;
		vk_info.useNativeOpticalFlowMode  = false;
	}
	vk_info.opticalFlowQueueCreateFlags = 0;

	const sl::Result info_res = g_slSetVulkanInfo(vk_info);
	if (info_res != sl::Result::eOk) {
		if (g_dlssg_enabled || g_log_enabled) {
			std::printf("%s: not loaded: slSetVulkanInfo failed (%s)\n",
			            g_dlssg_enabled ? "DLSSG" : "Reflex", sl::getResultAsStr(info_res));
			std::fflush(stdout);
		}
		Shutdown();
		return false;
	}

	// Obtain Streamline's Vulkan swapchain proxy functions from sl.interposer.dll
	// (ProgrammingGuideManualHooking.md:65-72, 332-340).
	auto get_vk = [](auto& fn, const char* name) {
		fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
		    g_sl_vkGetDeviceProcAddr(g_device, name));
		return fn != nullptr;
	};
	if (!get_vk(g_sl_create_swapchain, "vkCreateSwapchainKHR") ||
	    !get_vk(g_sl_destroy_swapchain, "vkDestroySwapchainKHR") ||
	    !get_vk(g_sl_get_swapchain_images, "vkGetSwapchainImagesKHR") ||
	    !get_vk(g_sl_acquire_next_image, "vkAcquireNextImageKHR") ||
	    !get_vk(g_sl_queue_present, "vkQueuePresentKHR")) {
		if (g_dlssg_enabled || g_log_enabled) {
			std::printf("%s: not loaded: sl.interposer.dll did not return Vulkan swapchain hooks\n",
			            g_dlssg_enabled ? "DLSSG" : "Reflex");
			std::fflush(stdout);
		}
		Shutdown();
		return false;
	}

	void* fn_ptr = nullptr;
	if (g_dlssg_enabled) {
		if (g_slGetFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fn_ptr) == sl::Result::eOk) {
			g_slDLSSGSetOptions = reinterpret_cast<PFun_slDLSSGSetOptions*>(fn_ptr);
		}
		if (g_slGetFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGGetState", fn_ptr) == sl::Result::eOk) {
			g_slDLSSGGetState = reinterpret_cast<PFun_slDLSSGGetState*>(fn_ptr);
		}
	}
	if (g_slGetFeatureFunction(sl::kFeatureReflex, "slReflexSetOptions", fn_ptr) == sl::Result::eOk) {
		g_slReflexSetOptions = reinterpret_cast<PFun_slReflexSetOptions*>(fn_ptr);
	}
	if (g_slGetFeatureFunction(sl::kFeatureReflex, "slReflexSleep", fn_ptr) == sl::Result::eOk) {
		g_slReflexSleep = reinterpret_cast<PFun_slReflexSleep*>(fn_ptr);
	}
	if (g_slGetFeatureFunction(sl::kFeatureReflex, "slReflexGetState", fn_ptr) == sl::Result::eOk) {
		g_slReflexGetState = reinterpret_cast<PFun_slReflexGetState*>(fn_ptr);
	}
	if (g_slGetFeatureFunction(sl::kFeaturePCL, "slPCLSetMarker", fn_ptr) == sl::Result::eOk) {
		g_slPCLSetMarker = reinterpret_cast<PFun_slPCLSetMarker*>(fn_ptr);
	}

	if (g_dlssg_enabled && (g_slDLSSGSetOptions == nullptr || g_slDLSSGGetState == nullptr)) {
		std::printf("DLSSG: not loaded: feature unsupported (slDLSSGSetOptions/GetState unavailable)\n");
		std::fflush(stdout);
		Shutdown();
		return false;
	}
	if (!g_dlssg_enabled && (g_slReflexSetOptions == nullptr || g_slReflexSleep == nullptr)) {
		if (g_log_enabled) {
			std::printf("Reflex: not loaded: slReflexSetOptions/Sleep unavailable\n");
			std::fflush(stdout);
		}
		Shutdown();
		return false;
	}

	(void)ApplyReflexMode(); // (Streamline remembers that Reflex is wanted; the swapchain gets it in CreateSwapchain.)

	g_active    = true;
	g_on_logged = false;
	g_reflex_active.store(g_slReflexSleep != nullptr, std::memory_order_release);
	return true;
}

bool CreateSwapchain(const vk::SwapchainCreateInfoKHR& create_info, bool hdr_active,
                     vk::SwapchainKHR& out_swapchain, std::vector<vk::Image>& out_images) {
	if (!g_active || g_sl_create_swapchain == nullptr || g_sl_get_swapchain_images == nullptr) {
		return false;
	}
	if (g_dlssg_enabled && hdr_active && create_info.imageFormat == vk::Format::eR16G16B16A16Sfloat) {
		// DLSS-G supports HDR10/BT.2100 (A2B10G10R10_UNORM), not FP16/scRGB (ProgrammingGuideDLSS_G.md:746-751).
		std::printf("DLSSG: not loaded: FP16 HDR swapchain format is unsupported by DLSS-G (use HDR10 or SDR)\n");
		std::fflush(stdout);
		return false;
	}

	VkSwapchainCreateInfoKHR vk_ci = static_cast<VkSwapchainCreateInfoKHR>(create_info);
	if (g_dlssg_enabled) {
		vk_ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	}

	VkSwapchainKHR raw_swap = VK_NULL_HANDLE;
	const VkResult cr = g_sl_create_swapchain(g_device, &vk_ci, nullptr, &raw_swap);
	if (cr != VK_SUCCESS || raw_swap == VK_NULL_HANDLE) {
		if (g_dlssg_enabled || g_log_enabled) {
			std::printf("%s: not loaded: Streamline vkCreateSwapchainKHR failed (%d)\n",
			            g_dlssg_enabled ? "DLSSG" : "Reflex", static_cast<int>(cr));
			std::fflush(stdout);
		}
		return false;
	}

	uint32_t img_count = 0;
	if (g_sl_get_swapchain_images(g_device, raw_swap, &img_count, nullptr) != VK_SUCCESS ||
	    img_count == 0) {
		g_sl_destroy_swapchain(g_device, raw_swap, nullptr);
		return false;
	}
	std::vector<VkImage> raw_images(img_count, VK_NULL_HANDLE);
	if (g_sl_get_swapchain_images(g_device, raw_swap, &img_count, raw_images.data()) != VK_SUCCESS) {
		g_sl_destroy_swapchain(g_device, raw_swap, nullptr);
		return false;
	}

	out_swapchain = vk::SwapchainKHR(raw_swap);
	out_images.resize(img_count);
	for (uint32_t i = 0; i < img_count; ++i) {
		out_images[i] = vk::Image(raw_images[i]);
	}

	if (!g_dlssg_enabled) {
		// The new swapchain has no Reflex mode yet (see ApplyReflexMode). The game's thread waits again after it.
		const sl::Result mode = ApplyReflexMode();
		if (g_log_enabled) {
			std::printf("Reflex: mode given to the swapchain (%s)\n", sl::getResultAsStr(mode));
			std::fflush(stdout);
		}
		g_reflex_swapchain_ready.store(mode == sl::Result::eOk, std::memory_order_release);
	}

	g_swapchain_w          = vk_ci.imageExtent.width;
	g_swapchain_h          = vk_ci.imageExtent.height;
	g_log_window_tp        = Clock::now();
	g_log_real_frames      = 0;
	g_log_generated_frames = 0;
	g_log_presented_frames = 0;

	if (!g_on_logged) {
		if (g_dlssg_enabled) {
			std::printf("DLSSG: on, %ux%u, 2x (Reflex Boost)\n", g_swapchain_w, g_swapchain_h);
			std::fflush(stdout);
		} else if (g_log_enabled) {
			std::printf("Reflex: on, %ux%u (low latency, no frame gen)\n", g_swapchain_w,
			            g_swapchain_h);
			std::fflush(stdout);
		}
		g_on_logged = true;
	}
	return true;
}

void DestroySwapchain(vk::SwapchainKHR swapchain) {
	if (!g_dlssg_enabled) {
		// A wait the game's thread has asked this swapchain for must be over before the swapchain goes: Streamline
		// waits up to 500 ms for the driver's signal outside its own lock (sl.chi/vknvll2.cpp, sleep).
		g_reflex_swapchain_ready.store(false, std::memory_order_release);
		const auto deadline = Clock::now() + std::chrono::milliseconds(600);
		while (g_sleep_inflight.load(std::memory_order_acquire) > 0 && Clock::now() < deadline) {
			Common::Thread::SleepMicro(200);
		}
	}
	if (swapchain != nullptr && g_sl_destroy_swapchain != nullptr && g_device != VK_NULL_HANDLE) {
		g_sl_destroy_swapchain(g_device, static_cast<VkSwapchainKHR>(swapchain), nullptr);
	}
	Common::LockGuard lock(g_state_mutex);
	g_pssr_frames.clear();
	g_has_hudless   = false;
	g_has_ui        = false;
	g_dlssg_on_last = false;
}

void* EndGuestSimulation() {
	if (!g_reflex_active.load(std::memory_order_acquire)) {
		return nullptr;
	}
	sl::FrameToken* token = nullptr;
	{
		Common::LockGuard lock(g_state_mutex);
		if (g_sim_token == nullptr) {
			g_sim_token = AllocFrameTokenLocked();
			if (g_sim_token != nullptr) {
				g_gpu_token_queue.push_back(g_sim_token);
				if (g_gpu_token_queue.size() > 32) {
					g_gpu_token_queue.pop_front();
				}
			}
		}
		token       = g_sim_token;
		g_sim_token = nullptr;
	}
	if (token != nullptr && g_slPCLSetMarker != nullptr &&
	    g_reflex_active.load(std::memory_order_acquire)) {
		(void)g_slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *token);
	}
	return static_cast<void*>(token);
}

void BeginNextGuestFrame() {
	if (!g_reflex_active.load(std::memory_order_acquire)) {
		return;
	}
	struct SleepGuard {
		SleepGuard() { g_sleep_inflight.fetch_add(1, std::memory_order_acq_rel); }
		~SleepGuard() { g_sleep_inflight.fetch_sub(1, std::memory_order_acq_rel); }
	} guard;
	if (!g_reflex_active.load(std::memory_order_acquire)) {
		return;
	}

	sl::FrameToken* next_token = nullptr;
	{
		Common::LockGuard lock(g_state_mutex);
		next_token  = AllocFrameTokenLocked();
		g_sim_token = next_token;
		if (next_token != nullptr) {
			g_gpu_token_queue.push_back(next_token);
			if (g_gpu_token_queue.size() > 32) {
				g_gpu_token_queue.pop_front();
			}
		}
	}
	if (next_token == nullptr) {
		return;
	}
	if (g_slReflexSleep != nullptr) {
		if (g_dlssg_enabled) {
			(void)g_slReflexSleep(*next_token);
		} else if (g_reflex_swapchain_ready.load(std::memory_order_acquire) &&
		           !g_reflex_sleep_busy.exchange(true, std::memory_order_acq_rel)) {
			// One wait at a time (two threads can end a frame: the GPU's flip and the game's own), and none
			// while the swapchain is being replaced.
			(void)g_slReflexSleep(*next_token);
			g_reflex_sleep_busy.store(false, std::memory_order_release);
		}
	}
	if (g_slPCLSetMarker != nullptr && g_reflex_active.load(std::memory_order_acquire)) {
		(void)g_slPCLSetMarker(sl::PCLMarker::eSimulationStart, *next_token);
	}
}

void OnGpuRenderStart() {
	if (!g_reflex_active.load(std::memory_order_acquire)) {
		return;
	}
	sl::FrameToken* token = nullptr;
	{
		Common::LockGuard lock(g_state_mutex);
		if (g_gpu_render_open) {
			return;
		}
		if (!g_gpu_token_queue.empty()) {
			token = g_gpu_token_queue.front();
			g_gpu_token_queue.pop_front();
		} else {
			// Frame 0 started on Thread_Gpu before the guest's first flip submit.
			if (g_sim_token == nullptr) {
				g_sim_token = AllocFrameTokenLocked();
			}
			token = g_sim_token;
		}
		g_gpu_token       = token;
		g_gpu_render_open = true;
	}
	if (token != nullptr && g_slPCLSetMarker != nullptr &&
	    g_reflex_active.load(std::memory_order_acquire)) {
		(void)g_slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *token);
	}
}

void OnGpuRenderEnd(void* flip_token) {
	if (!g_reflex_active.load(std::memory_order_acquire)) {
		return;
	}
	sl::FrameToken* token = nullptr;
	{
		Common::LockGuard lock(g_state_mutex);
		if (!g_gpu_render_open && flip_token == nullptr) {
			return;
		}
		token             = g_gpu_token != nullptr ? g_gpu_token : static_cast<sl::FrameToken*>(flip_token);
		g_gpu_token       = nullptr;
		g_gpu_render_open = false;
	}
	if (token != nullptr && g_slPCLSetMarker != nullptr &&
	    g_reflex_active.load(std::memory_order_acquire)) {
		(void)g_slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *token);
	}
}

void* CurrentGpuFrameToken() {
	if (!g_reflex_active.load(std::memory_order_acquire)) {
		return nullptr;
	}
	Common::LockGuard lock(g_state_mutex);
	return static_cast<void*>(g_gpu_token);
}

void SetCurrentPresentToken(void* token) {
	t_present_token = static_cast<sl::FrameToken*>(token);
}

bool GetReflexLatencyStats(ReflexLatencyStats& out) {
	out = {};
	if (!g_reflex_active.load(std::memory_order_acquire) || g_slReflexGetState == nullptr) {
		return false;
	}
	sl::ReflexState state {};
	sl::Result      res = sl::Result::eErrorNotInitialized;
	{
		Common::LockGuard api_lock(g_reflex_api_mutex);
		if (!g_reflex_active.load(std::memory_order_acquire) || g_slReflexGetState == nullptr) {
			return false;
		}
		res = g_slReflexGetState(state);
	}
	if (res != sl::Result::eOk || !state.latencyReportAvailable) {
		return false;
	}

	std::vector<double> sim_to_present;
	std::vector<double> sim_to_gpu_end;
	sim_to_present.reserve(sl::kReflexFrameReportCount);
	sim_to_gpu_end.reserve(sl::kReflexFrameReportCount);
	for (int i = 0; i < sl::kReflexFrameReportCount; ++i) {
		const auto& r = state.frameReport[i];
		if (r.simStartTime == 0 || r.presentEndTime < r.simStartTime) {
			continue;
		}
		sim_to_present.push_back(static_cast<double>(r.presentEndTime - r.simStartTime) * 1e-3);
		if (r.gpuRenderEndTime >= r.simStartTime && r.gpuRenderEndTime != 0) {
			sim_to_gpu_end.push_back(static_cast<double>(r.gpuRenderEndTime - r.simStartTime) * 1e-3);
		}
	}
	if (sim_to_present.empty()) {
		return false;
	}
	std::sort(sim_to_present.begin(), sim_to_present.end());
	const size_t n            = sim_to_present.size();
	out.sim_to_present_p50_ms = sim_to_present[(n - 1) * 50 / 100];
	out.sim_to_present_p95_ms = sim_to_present[(n - 1) * 95 / 100];
	out.sim_to_present_max_ms = sim_to_present.back();
	out.sample_count          = static_cast<uint32_t>(n);
	if (!sim_to_gpu_end.empty()) {
		std::sort(sim_to_gpu_end.begin(), sim_to_gpu_end.end());
		out.sim_to_gpu_end_p50_ms = sim_to_gpu_end[(sim_to_gpu_end.size() - 1) * 50 / 100];
		out.has_gpu_end           = true;
	}
	return true;
}

vk::Result AcquireNextImage(vk::SwapchainKHR swapchain, uint64_t timeout, vk::Semaphore semaphore,
                            uint32_t& out_image_index) {
	if (g_sl_acquire_next_image == nullptr) {
		return vk::Result::eErrorOutOfDateKHR;
	}
	const VkResult res = g_sl_acquire_next_image(
	    g_device, static_cast<VkSwapchainKHR>(swapchain), timeout,
	    static_cast<VkSemaphore>(semaphore), VK_NULL_HANDLE, &out_image_index);
	if (res == VK_ERROR_DEVICE_LOST) {
		g_reflex_active.store(false, std::memory_order_release);
	}
	return static_cast<vk::Result>(res);
}

void Prepare(vk::CommandBuffer command, const PrepareFrame& frame, const Resource& depth,
             const Resource& motion) {
	if (!g_active || !g_dlssg_enabled || g_slSetTagForFrame == nullptr) {
		return;
	}
	Common::LockGuard lock(g_state_mutex);
	sl::FrameToken*   token = g_gpu_token;
	if (token == nullptr) {
		if (!g_gpu_token_queue.empty()) {
			token = g_gpu_token_queue.front();
			g_gpu_token_queue.pop_front();
		} else {
			if (g_sim_token == nullptr) {
				g_sim_token = AllocFrameTokenLocked();
			}
			token = g_sim_token;
		}
		g_gpu_token       = token;
		g_gpu_render_open = true;
	}
	if (token == nullptr) {
		return;
	}

	// Tag depth and motion vectors right after PSSR2 while they are in eShaderReadOnlyOptimal.
	// Using eOnlyValidNow on the render command buffer makes Streamline copy them immediately so
	// subsequent guest passes cannot corrupt them before Present() (ProgrammingGuideDLSS_G.md:274-289).
	sl::Resource depth_res {};
	sl::Resource motion_res {};
	FillSlResource(depth, depth_res);
	FillSlResource(motion, motion_res);

	const sl::Extent render_ext {0, 0, frame.width, frame.height};
	const sl::ResourceTag tags[2] = {
	    sl::ResourceTag(&depth_res, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow,
	                    &render_ext),
	    sl::ResourceTag(&motion_res, sl::kBufferTypeMotionVectors,
	                    sl::ResourceLifecycle::eOnlyValidNow, &render_ext),
	};
	(void)g_slSetTagForFrame(*token, g_viewport, tags, 2,
	                         static_cast<sl::CommandBuffer*>(static_cast<VkCommandBuffer>(command)));

	auto it = std::find_if(g_pssr_frames.begin(), g_pssr_frames.end(),
	                       [token](const PssrFrameEntry& e) { return e.token == token; });
	if (it != g_pssr_frames.end()) {
		it->frame = frame;
	} else {
		g_pssr_frames.push_back({token, frame});
		if (g_pssr_frames.size() > 16) {
			g_pssr_frames.pop_front();
		}
	}
}

void SetPresentOverlayResources(const Resource* hudless, const Resource* ui_color_alpha,
                                vk::Rect2D target_rect) {
	if (!g_active || !g_dlssg_enabled) {
		return;
	}
	Common::LockGuard lock(g_state_mutex);
	g_target_rect = target_rect;
	if (hudless != nullptr && hudless->image != VK_NULL_HANDLE) {
		g_hudless_res = *hudless;
		g_has_hudless = true;
	} else {
		g_has_hudless = false;
	}
	if (ui_color_alpha != nullptr && ui_color_alpha->image != VK_NULL_HANDLE) {
		g_ui_res = *ui_color_alpha;
		g_has_ui = true;
	} else {
		g_has_ui = false;
	}
}

vk::Result Present(vk::SwapchainKHR swapchain, uint32_t image_index, vk::Semaphore wait_semaphore,
                   bool new_frame) {
	if (g_sl_queue_present == nullptr) {
		return vk::Result::eErrorOutOfDateKHR;
	}

	// Repeated or overlay-only presents (new_frame == false) never sleep, never allocate a new
	// FrameToken, and never emit PCL markers.
	sl::FrameToken* token     = new_frame ? t_present_token : nullptr;
	bool            enable_fg = false;
	if (g_dlssg_enabled) {
		Common::LockGuard lock(g_state_mutex);
		PrepareFrame      pssr_frame {};
		bool              has_pssr = false;
		if (new_frame && token != nullptr) {
			auto it = std::find_if(g_pssr_frames.begin(), g_pssr_frames.end(),
			                       [token](const PssrFrameEntry& e) { return e.token == token; });
			if (it != g_pssr_frames.end()) {
				pssr_frame = it->frame;
				has_pssr   = true;
			}
		}
		enable_fg = new_frame && has_pssr && token != nullptr;

		// Fixed 2x (numFramesToGenerate = 1). On frames without a PSSR2 request (menus,
		// loading screens, paused/repeated frames), set mode = eOff with
		// eRetainResourcesWhenOff so toggling in and out does not reallocate or stutter
		// (ProgrammingGuideDLSS_G.md:588-604).
		sl::DLSSGOptions opts {};
		opts.mode                = enable_fg ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
		opts.numFramesToGenerate = 1;
		opts.flags               = sl::DLSSGFlags::eRetainResourcesWhenOff;
		if (g_slDLSSGSetOptions != nullptr) {
			(void)g_slDLSSGSetOptions(g_viewport, opts);
		}

		if (token != nullptr) {
			if (enable_fg) {
				// Populate sl::Constants from PSSR2. Camera matrices/basis vectors are not provided
				// by PSSR2 and remain at Streamline's INVALID_FLOAT / default sentinel values.
				sl::Constants consts {};
				consts.jitterOffset = {pssr_frame.jitter[0], pssr_frame.jitter[1]};
				// Streamline expects mvecScale to convert stored motion vectors to normalized UV
				// [-1, 1] / [0, 1] space; PSSR2 motion_scale converts to pixel units.
				const float inv_w = pssr_frame.width > 0
				                        ? (1.0f / static_cast<float>(pssr_frame.width))
				                        : 1.0f;
				const float inv_h = pssr_frame.height > 0
				                        ? (1.0f / static_cast<float>(pssr_frame.height))
				                        : 1.0f;
				consts.mvecScale = {pssr_frame.motion_scale[0] * inv_w,
				                    pssr_frame.motion_scale[1] * inv_h};
				if (pssr_frame.width > 0 && pssr_frame.height > 0) {
					consts.cameraAspectRatio =
					    static_cast<float>(pssr_frame.width) /
					    static_cast<float>(pssr_frame.height);
				}
				consts.depthInverted         = pssr_frame.reverse_depth ? sl::Boolean::eTrue
				                                                        : sl::Boolean::eFalse;
				consts.cameraMotionIncluded  = sl::Boolean::eTrue;
				consts.motionVectorsJittered = sl::Boolean::eFalse;
				consts.motionVectors3D       = sl::Boolean::eFalse;
				consts.motionVectorsDilated  = sl::Boolean::eFalse;
				consts.reset               = (pssr_frame.reset || !g_dlssg_on_last)
				                                 ? sl::Boolean::eTrue
				                                 : sl::Boolean::eFalse;
				consts.orthographicProjection = sl::Boolean::eFalse;
				if (g_slSetConstants != nullptr) {
					(void)g_slSetConstants(consts, *token, g_viewport);
				}

				// Tag optional HUD-less, UI Color+Alpha, and letterboxed backbuffer subrect.
				std::array<sl::ResourceTag, 3> extra_tags {};
				uint32_t                       extra_count = 0;
				sl::Resource                   hudless_sl {};
				sl::Resource                   ui_sl {};
				const sl::Extent               full_ext {0, 0, g_swapchain_w, g_swapchain_h};

				if (g_has_hudless) {
					FillSlResource(g_hudless_res, hudless_sl);
					extra_tags[extra_count++] =
					    sl::ResourceTag(&hudless_sl, sl::kBufferTypeHUDLessColor,
					                    sl::ResourceLifecycle::eValidUntilPresent, &full_ext);
				} else {
					extra_tags[extra_count++] =
					    sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor,
					                    sl::ResourceLifecycle::eValidUntilPresent);
				}
				if (g_has_ui) {
					FillSlResource(g_ui_res, ui_sl);
					extra_tags[extra_count++] =
					    sl::ResourceTag(&ui_sl, sl::kBufferTypeUIColorAndAlpha,
					                    sl::ResourceLifecycle::eValidUntilPresent, &full_ext);
				} else {
					extra_tags[extra_count++] =
					    sl::ResourceTag(nullptr, sl::kBufferTypeUIColorAndAlpha,
					                    sl::ResourceLifecycle::eValidUntilPresent);
				}
				if (g_target_rect.extent.width > 0 && g_target_rect.extent.height > 0 &&
				    (g_target_rect.offset.x != 0 || g_target_rect.offset.y != 0 ||
				     g_target_rect.extent.width != g_swapchain_w ||
				     g_target_rect.extent.height != g_swapchain_h)) {
					const sl::Extent subrect {static_cast<uint32_t>(g_target_rect.offset.y),
					                          static_cast<uint32_t>(g_target_rect.offset.x),
					                          g_target_rect.extent.width,
					                          g_target_rect.extent.height};
					extra_tags[extra_count++] =
					    sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer,
					                    sl::ResourceLifecycle::eValidUntilPresent, &subrect);
				}
				if (g_slSetTagForFrame != nullptr && extra_count > 0) {
					(void)g_slSetTagForFrame(*token, g_viewport, extra_tags.data(), extra_count,
					                         nullptr);
				}
			} else if (g_slSetTagForFrame != nullptr) {
				// Clear tags when DLSS-G is off (ProgrammingGuideDLSS_G.md:946).
				const sl::ResourceTag clear_tags[4] = {
				    sl::ResourceTag(nullptr, sl::kBufferTypeDepth,
				                    sl::ResourceLifecycle::eValidUntilPresent),
				    sl::ResourceTag(nullptr, sl::kBufferTypeMotionVectors,
				                    sl::ResourceLifecycle::eValidUntilPresent),
				    sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor,
				                    sl::ResourceLifecycle::eValidUntilPresent),
				    sl::ResourceTag(nullptr, sl::kBufferTypeUIColorAndAlpha,
				                    sl::ResourceLifecycle::eValidUntilPresent),
				};
				(void)g_slSetTagForFrame(*token, g_viewport, clear_tags, 4, nullptr);
			}
		}

		g_has_hudless   = false;
		g_has_ui        = false;
		g_dlssg_on_last = enable_fg;
	}

	const bool emit_present_markers =
	    new_frame && token != nullptr && g_slPCLSetMarker != nullptr &&
	    g_reflex_active.load(std::memory_order_acquire);
	if (emit_present_markers) {
		(void)g_slPCLSetMarker(sl::PCLMarker::ePresentStart, *token);
	}

	const VkSwapchainKHR raw_swap = static_cast<VkSwapchainKHR>(swapchain);
	const VkSemaphore    raw_wait = static_cast<VkSemaphore>(wait_semaphore);
	VkPresentInfoKHR     present {};
	present.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present.waitSemaphoreCount = 1;
	present.pWaitSemaphores    = &raw_wait;
	present.swapchainCount     = 1;
	present.pSwapchains        = &raw_swap;
	present.pImageIndices      = &image_index;

	VkResult res = VK_SUCCESS;
	{
		Common::LockGuard q_lock(g_graphics->queue_mutex);
		res = g_sl_queue_present(static_cast<VkQueue>(g_graphics->queue), &present);
	}
	if (res == VK_ERROR_DEVICE_LOST) {
		g_reflex_active.store(false, std::memory_order_release);
	}

	if (emit_present_markers && g_reflex_active.load(std::memory_order_acquire)) {
		(void)g_slPCLSetMarker(sl::PCLMarker::ePresentEnd, *token);
	}

	if (g_dlssg_enabled && res == VK_SUCCESS && token != nullptr) {
		Common::LockGuard lock(g_state_mutex);
		auto it = std::find_if(g_pssr_frames.begin(), g_pssr_frames.end(),
		                       [token](const PssrFrameEntry& e) { return e.token == token; });
		if (it != g_pssr_frames.end()) {
			g_pssr_frames.erase(g_pssr_frames.begin(), std::next(it));
		}
	}

	// Per second: the F3 overlay's frame generation line; with KYTY_DLSSG_LOG=1 also the log line.
	if (g_dlssg_enabled && new_frame) {
		g_log_real_frames++;
		const uint64_t est_presented = enable_fg ? 2u : 1u;
		g_log_presented_frames += est_presented;
		g_log_generated_frames += (est_presented - 1u);

		const auto  now = Clock::now();
		const float sec = std::chrono::duration<float>(now - g_log_window_tp).count();
		if (sec >= 1.0f) {
			sl::DLSSGState state {};
			if (g_slDLSSGGetState != nullptr) {
				// Query VRAM estimate only on the 1-second log tick, never every frame
				// (ProgrammingGuideDLSS_G.md:787-789, 885-891).
				sl::DLSSGOptions query_opts {};
				query_opts.mode                = enable_fg ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
				query_opts.numFramesToGenerate = 1;
				query_opts.flags               = g_log_enabled ? sl::DLSSGFlags::eRetainResourcesWhenOff |
				                                                     sl::DLSSGFlags::eRequestVRAMEstimate
				                                               : sl::DLSSGFlags::eRetainResourcesWhenOff;
				(void)g_slDLSSGGetState(g_viewport, state, &query_opts);
			}
			const double vram_mb =
			    static_cast<double>(state.estimatedVRAMUsageInBytes) / (1024.0 * 1024.0);
			// Shown = real frames times what the last present actually showed (2 with one generated frame).
			const uint32_t shown_per_real = state.numFramesActuallyPresented;
			if (shown_per_real > 1u) {
				g_hud.fg_generated.fetch_add(static_cast<uint32_t>(g_log_generated_frames), std::memory_order_relaxed);
			}
			g_hud.fg_shown_x10.store(enable_fg && shown_per_real > 1u
			                             ? static_cast<uint32_t>(static_cast<double>(g_log_real_frames) * shown_per_real * 10.0 / sec)
			                             : 0u,
			                         std::memory_order_relaxed);
			if (g_log_enabled) {
				std::printf("DLSSG: %.1f real/s, %.1f gen/s, %.1f presented/s | state=%s "
				            "presented=%u maxGen=%u vram=%.1f MiB\n",
				            static_cast<double>(g_log_real_frames) / sec,
				            static_cast<double>(g_log_generated_frames) / sec,
				            static_cast<double>(g_log_presented_frames) / sec,
				            DlssgStatusName(state.status).c_str(), state.numFramesActuallyPresented,
				            state.numFramesToGenerateMax, vram_mb);
				std::fflush(stdout);
			}
			g_log_window_tp        = now;
			g_log_real_frames      = 0;
			g_log_generated_frames = 0;
			g_log_presented_frames = 0;
		}
	}

	return static_cast<vk::Result>(res);
}

void Shutdown() {
	g_reflex_active.store(false, std::memory_order_release);
	g_reflex_swapchain_ready.store(false, std::memory_order_release);
	if (g_slReflexSetOptions != nullptr) {
		Common::LockGuard api_lock(g_reflex_api_mutex);
		sl::ReflexOptions off_opts {};
		off_opts.mode = sl::ReflexMode::eOff;
		(void)g_slReflexSetOptions(off_opts);
	}
	const auto deadline = Clock::now() + std::chrono::milliseconds(250);
	while (g_sleep_inflight.load(std::memory_order_acquire) > 0 && Clock::now() < deadline) {
		Common::Thread::SleepMicro(500);
	}
	if (g_sl_inited && g_slShutdown != nullptr) {
		(void)g_slShutdown();
		g_sl_inited = false;
	}
	g_graphics = nullptr;
	g_device   = VK_NULL_HANDLE;
	g_inst_ext_storage.clear();
	g_inst_ext_ptrs.clear();
	g_dev_ext_storage.clear();
	g_dev_ext_ptrs.clear();
	g_req_graphics_queues     = 0;
	g_req_compute_queues      = 0;
	g_req_optical_flow_queues = 0;
	{
		Common::LockGuard lock(g_state_mutex);
		g_sim_token       = nullptr;
		g_gpu_token       = nullptr;
		g_gpu_render_open = false;
		g_gpu_token_queue.clear();
		g_pssr_frames.clear();
		g_has_hudless     = false;
		g_has_ui          = false;
		g_dlssg_on_last   = false;
	}
	g_on_logged = false;
	UnloadModules();
}

} // namespace Libs::Graphics::Dlssg
