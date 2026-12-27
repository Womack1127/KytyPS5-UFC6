# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DOUT=<folder> [-DGLSLANG=<glslangValidator>] -P shaders.cmake: the shaders of chain_order_vulkan, one <name>.h each.
if(NOT GLSLANG)
	set(GLSLANG glslangValidator)
endif()
file(GLOB shaders "${CMAKE_CURRENT_LIST_DIR}/shaders/*")
foreach(shader ${shaders})
	get_filename_component(name "${shader}" NAME)
	string(REPLACE "." "_" variable "${name}")
	execute_process(COMMAND "${GLSLANG}" -V --target-env vulkan1.3 "${shader}" --vn "${variable}_spv" -o "${OUT}/${variable}.h" RESULT_VARIABLE result OUTPUT_VARIABLE text)
	if(NOT result EQUAL 0)
		message(FATAL_ERROR "${name}: ${text}")
	endif()
endforeach()
