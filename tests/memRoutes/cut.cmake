# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<folder> -P cut.cmake
# Cuts the log's "memroutes: " line out of the engine's file for memroutes_tests: mem_routes_cut.inc in OUT. If it is not where it was, that
# file holds an #error, and only this test stops.
set(file graphics/presentation/window/vulkanWindow.cpp)
file(READ "${SOURCE}/${file}" all)
string(FIND "${all}" "static std::string MemRoutesLine(const GraphicContext& graphics) {" begin)
string(FIND "${all}" "static vk::Device VulkanCreateDevice(" end)
set(text "#error \"adapt tests/memRoutes/cut.cmake: ${file}\"\n")
if(NOT begin EQUAL -1 AND end GREATER begin)
	math(EXPR length "${end} - ${begin}")
	string(SUBSTRING "${all}" ${begin} ${length} text)
endif()
# Called once, behind the choice of the card and in front of the first device.
set(place true)
set(rest "${all}")
foreach(step "void WindowContext::CreateVulkan(" "VulkanFindPhysicalDevice(graphic_ctx.instance" "graphic_ctx.physical_device_properties = " "enumerateDeviceExtensionProperties("
	"PrintMemRoutes(graphic_ctx);" "const size_t dlss_first" "VulkanCreateDevice(graphic_ctx")
	string(FIND "${rest}" "${step}" at)
	if(at EQUAL -1)
		message(WARNING "memroutes_tests: '${step}' is not in ${file} where it was.")
		set(place false)
		break()
	endif()
	string(SUBSTRING "${rest}" ${at} -1 rest)
endforeach()
string(REGEX MATCHALL "PrintMemRoutes\\(" calls "${all}")
list(LENGTH calls calls)
string(REGEX MATCHALL "MemRoutesLine\\(|\"memroutes: " lines "${all}")
list(LENGTH lines lines)
file(WRITE "${OUT}/mem_routes_cut.inc" "// Made by tests/memRoutes/cut.cmake from the engine's file.\n#if defined(MEM_ROUTES_PLACE)\nconstexpr bool InPlace = ${place};\nconstexpr int  Mentioned = ${calls}, Lines = ${lines};\n\
#else\n${text}#endif\n")
