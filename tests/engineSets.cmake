# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSRC=<src> -P engineSets.cmake: a descriptor set of the engine's own goes through PushEngineSet (engineSets.h).
file(GLOB_RECURSE files "${SRC}/graphics/*.cpp" "${SRC}/graphics/*.h")
foreach(file ${files})
	if(file MATCHES "(engineSets\\.h|pipeline/descriptors\\.cpp|commandHooks\\.cpp)$")
		continue()
	endif()
	file(READ "${file}" text)
	if(text MATCHES "(ushDescriptorSet(KHR|2|WithTemplate)?|[.>]bindDescriptorSets2?) *\\(")
		message(SEND_ERROR "${file}: ${CMAKE_MATCH_0}...) is not announced: use PushEngineSet (engineSets.h)")
	endif()
endforeach()
