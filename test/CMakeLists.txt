# See README.md for usage instructions
add_definitions(-DCATCH_AMALGAMATED_CUSTOM_MAIN)
# defines spring_test_compile_fail macro
include(${CMAKE_CURRENT_SOURCE_DIR}/tools/CompileFailTest/CompileFailTest.cmake)

if    (UNIX AND NOT APPLE AND NOT MINGW AND
       NOT (CMAKE_SYSTEM_NAME MATCHES "OpenBSD"))
	find_library(REALTIME_LIBRARY rt)

	if    (PREFER_STATIC_LIBS AND NOT EXISTS "${REALTIME_LIBRARY}")
		message(FATAL_ERROR "librt.[so|a] not found! Needed by std::chrono when statically linked!")
	endif (PREFER_STATIC_LIBS AND NOT EXISTS "${REALTIME_LIBRARY}")
else  (UNIX AND NOT APPLE AND NOT MINGW AND
       NOT (CMAKE_SYSTEM_NAME MATCHES "OpenBSD"))
	set(REALTIME_LIBRARY "")
endif (UNIX AND NOT APPLE AND NOT MINGW AND
       NOT (CMAKE_SYSTEM_NAME MATCHES "OpenBSD"))

ADD_SUBDIRECTORY(lib/catch2)
# Engine-wide -fsingle-precision-constant (gcc) makes `0.` a float, which
# triggers an ISO ambiguity error against Catch2's float/double overloads.
# Build the vendored Catch2 without that flag.
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	target_compile_options(Catch2 PRIVATE -fno-single-precision-constant)
endif()

include_directories(${CMAKE_BINARY_DIR}/src-generated/engine)

set(ENGINE_SOURCE_DIR "${CMAKE_SOURCE_DIR}/rts")
include_directories(${ENGINE_SOURCE_DIR})
include_directories(${ENGINE_SOURCE_DIR}/lib/asio/include)
include_directories(${ENGINE_SOURCE_DIR}/lib/nowide/include)
include_directories(${ENGINE_SOURCE_DIR}/WasmInterface/runtime)
include_directories(${ENGINE_SOURCE_DIR}/WasmInterface/core/host)
include_directories(${ENGINE_SOURCE_DIR}/WasmInterface/core/bindings)
include_directories(${ENGINE_SOURCE_DIR}/WasmInterface/system)

add_definitions(-DSYNCCHECK -DUNIT_TEST)
remove_definitions(-DTHREADPOOL)

if (WIN32)
	execute_process(COMMAND ping -6 ::1 -n 1
		RESULT_VARIABLE IPV6_RET
		ERROR_QUIET)
else(WIN32)
	execute_process(COMMAND ping6 -c 1 ::1
		RESULT_VARIABLE IPV6_RET
		ERROR_QUIET)
endif (WIN32)

if (NOT ${IPV6_RET} EQUAL 0)
	add_definitions(-DNO_IPV6)
	message(STATUS "No ipv6 support, disabling test")
endif (NOT ${IPV6_RET} EQUAL 0)

set(test_List_sources
	"${ENGINE_SOURCE_DIR}/System/SafeCStrings.c"
	"${ENGINE_SOURCE_DIR}/System/Log/Backend.cpp"
	"${ENGINE_SOURCE_DIR}/System/Log/LogUtil.c"
	"${ENGINE_SOURCE_DIR}/System/Log/DefaultFilter.cpp"
	"${ENGINE_SOURCE_DIR}/System/Log/DefaultFormatter.cpp"
	"${ENGINE_SOURCE_DIR}/System/Log/FramePrefixer.cpp"
	"${ENGINE_SOURCE_DIR}/System/Log/ConsoleSink.cpp"
	"${ENGINE_SOURCE_DIR}/System/Log/StreamSink.cpp"
)

set(test_Catch_main
	"lib/catch2/catch_main.cpp"
)

set(test_Common_sources "")
list(APPEND test_Common_sources
	${test_List_sources}
	${test_Catch_main}
)

add_library(test_sim_render_state STATIC "${ENGINE_SOURCE_DIR}/System/SimRenderState.cpp")
set(test_common_libraries
	test_sim_render_state
	Tracy::TracyClient
	Catch2
	fmt::fmt
)

if(NOT TARGET tests)
	add_custom_target(tests)
endif()
# the JUnit report is each test's status (passed, failed, a crash, a timeout) for CI to judge
add_custom_target(check ${CMAKE_CTEST_COMMAND} --output-on-failure -V --output-junit "${CMAKE_CURRENT_BINARY_DIR}/ctest-junit.xml"
	DEPENDS engine-headless)
add_custom_target(install-tests)

macro (add_spring_test target sources libraries flags)
	add_test(NAME test${target} COMMAND test_${target})
	add_dependencies(tests test_${target})
	add_dependencies(check test_${target})
	add_dependencies(install-tests test_${target})
	add_executable(test_${target} ${sources})
	set(test_libraries ${test_common_libraries})
	if(${ARGC} GREATER 4)
		list(REMOVE_ITEM test_libraries Catch2)
		list(APPEND test_libraries ${ARGV4})
	endif()
	target_link_libraries(test_${target} ${libraries} ${test_libraries})
	set_target_properties(test_${target} PROPERTIES COMPILE_FLAGS "${flags}")
	# The engine links with mold when docker-build-v2/build.sh finds one (SPRING_BUILD_MOLD).
	# mold takes more members out of static libraries than gold, and several tests only link
	# because gold leaves them out (UDPConnection.o next to the test's own copy, PoolArchive.o
	# without FileSystem), so the tests stay on gold.
	if(CMAKE_EXE_LINKER_FLAGS MATCHES "-fuse-ld=mold")
		target_link_options(test_${target} PRIVATE -fuse-ld=gold)
	endif()
	#install(TARGETS test_${target} DESTINATION ${BINDIR})
endmacro()

################################################################################
### Wasm Core interface policy/resource/runtime tests

	set(test_name WasmModuleManifest)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/WasmInterface/TestWasmModuleManifest.cpp"
			"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmEnvironment.cpp"
			"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmModuleManifest.cpp"
			"${ENGINE_SOURCE_DIR}/System/Sync/SHA512.cpp"
			${test_List_sources}
			${test_Catch_main}
		)
	add_spring_test(${test_name} "${test_src}" "recoil-wasmtime" "-DNOT_USING_CREG -DNOT_USING_STREFLOP")
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/wasm)

################################################################################
### Deterministic Wasm jobs: use the real engine pool, not std::thread mocks.
	# Wasmtime owns SIGILL/SEGV (or SEH) while executing JIT code. Catch's
	# per-test handlers replace those after the first case and mistake a later
	# intentional guest trap for a native crash. Keep this setting local to the
	# JIT tests; genuine native crashes still terminate the process and fail CTest.
	add_library(Catch2Wasm STATIC lib/catch2/catch_amalgamated.cpp)
	target_include_directories(Catch2Wasm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/lib/catch2)
	target_compile_definitions(Catch2Wasm PUBLIC CATCH_CONFIG_NO_POSIX_SIGNALS CATCH_CONFIG_NO_WINDOWS_SEH)
	if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		target_compile_options(Catch2Wasm PRIVATE -fno-single-precision-constant)
	endif()
	set(test_name WasmSyncedJobs)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/WasmInterface/TestWasmSyncedJobs.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/jobs/WasmJobProgram.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/jobs/WasmJobThreads.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/jobs/WasmSyncedJobs.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmRuntime.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmNanSinks.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmEnvironment.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/host/WasmCoreValidation.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/host/WasmCoreState.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/host/WasmCoreAbi.cpp"
		"${ENGINE_SOURCE_DIR}/System/Sync/SHA512.cpp"
		"${ENGINE_SOURCE_DIR}/System/Threading/ThreadPool.cpp"
		"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
		"${ENGINE_SOURCE_DIR}/System/Platform/CpuID.cpp"
		"${ENGINE_SOURCE_DIR}/System/Platform/CpuTopologyCommon.cpp"
		"${ENGINE_SOURCE_DIR}/System/Platform/Threading.cpp"
		${sources_engine_System_Threading}
		${test_Common_sources}
	)
	if(WIN32)
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Win/CpuTopology.cpp")
	else()
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Linux/CpuTopology.cpp")
	endif()
	add_spring_test(${test_name} "${test_src}" "recoil-wasmtime;${WINMM_LIBRARY}"
		"-DTHREADPOOL -DUNITSYNC -DNOT_USING_CREG -DNOT_USING_STREFLOP" Catch2Wasm)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/wasm)
	target_compile_definitions(test_${test_name} PRIVATE
		WASM_JOB_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/wasm_api/data/synced_jobs/worker.wat"
		WASM_TEST_DIRECTORY="${CMAKE_CURRENT_BINARY_DIR}")
	if(UNIX AND NOT APPLE AND CMAKE_CXX_FLAGS MATCHES "sanitize=thread")
		# The prebuilt Rust compiler's Rayon synchronization is uninstrumented.
		# Also model the uninstrumented VM allocator's address reuse with a
		# test-only lifecycle lock. Native dispatch/results remain parallel.
		target_compile_definitions(test_${test_name} PRIVATE RECOIL_WASM_TSAN_TEST=1)
		target_link_options(test_${test_name} PRIVATE "LINKER:--wrap=wasm_engine_new_with_config"
			"LINKER:--wrap=wasmtime_linker_instantiate" "LINKER:--wrap=wasmtime_store_delete")
	endif()

################################################################################
### NaN canonicalization at sinks gives what global canonicalization gives.
	set(test_name WasmNanSinks)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/WasmInterface/TestWasmNanSinks.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmNanSinks.cpp"
		${test_Common_sources}
	)
	add_spring_test(${test_name} "${test_src}" "recoil-wasmtime;${WINMM_LIBRARY}"
		"-DNOT_USING_CREG -DNOT_USING_STREFLOP" Catch2Wasm)

################################################################################
### Which units changed what since a reader last asked (CUnitChangeLog).
	set(test_name UnitChangeLog)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Units/testUnitChangeLog.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Units/testCommandQueueMarks.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Units/testWeaponFrames.cpp"
		"${ENGINE_SOURCE_DIR}/Sim/Units/UnitChangeLog.cpp"
		"${ENGINE_SOURCE_DIR}/Sim/Units/CommandAI/Command.cpp"
		"${ENGINE_SOURCE_DIR}/System/float3.cpp"
		${test_Common_sources}
	)
	add_spring_test(${test_name} "${test_src}" "Threads::Threads" "-DNOT_USING_CREG -DNOT_USING_STREFLOP")

################################################################################
### Column bulk reads (mass and current command) through spring:columns.
	set(test_name WasmColumns)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/WasmInterface/TestWasmColumns.cpp"
		"${ENGINE_SOURCE_DIR}/NativeInterface/ApiCallRecord.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/bindings/WasmCoreColumnsBindings.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/bindings/WasmCoreColumnsCore.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/bindings/WasmCoreImport.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/host/WasmCoreAbi.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/core/host/WasmCoreState.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmEnvironment.cpp"
		"${ENGINE_SOURCE_DIR}/WasmInterface/runtime/WasmResources.cpp"
		${test_Common_sources}
	)
	add_spring_test(${test_name} "${test_src}" "recoil-wasmtime;prd::jsoncpp;${WINMM_LIBRARY}"
		"-DNOT_USING_CREG -DNOT_USING_STREFLOP" Catch2Wasm)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/wasm)

################################################################################
### A console line of any length, into a guest's scratch; the chat input's Tab listing.
	set(test_name WasmConsoleLineFit)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/WasmInterface/TestWasmConsoleLineFit.cpp"
		"${ENGINE_SOURCE_DIR}/Game/WordCompletion.cpp"
		${test_Common_sources}
	)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP")

################################################################################
### Native errors must keep their ABI values in either platform-header order.
	set(test_name NativeErrorCodes)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/NativeInterface/TestNativeErrorsPlatformFirst.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/NativeInterface/TestNativeErrorsApiFirst.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/NativeInterface/TestNativeCallAuthority.cpp"
		${test_Common_sources}
	)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP")

################################################################################
### Local transport: no socket or CI network access required.
	set(test_name LocalConnection)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Net/TestLocalConnection.cpp"
		"${ENGINE_SOURCE_DIR}/Game/GameVersion.cpp"
		"${ENGINE_SOURCE_DIR}/Net/Protocol/BaseNetProtocol.cpp"
		"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
		${sources_engine_System_Threading}
		${test_Common_sources}
	)
	add_spring_test(${test_name} "${test_src}" "engineSystemNet;${REALTIME_LIBRARY};${WINMM_LIBRARY}"
		"-DNOT_USING_CREG -DNOT_USING_STREFLOP")
	add_dependencies(test_LocalConnection generateVersionFiles)

################################################################################
### UDPListener
# disabled for travis: https://springrts.com/mantis/view.php?id=5014
if(NOT DEFINED ENV{CI})
	set(test_name UDPListener)
	set(test_src
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Net/TestUDPListener.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Net/TestUDPBadData.cpp"
		"${ENGINE_SOURCE_DIR}/Game/GameVersion.cpp"
		"${ENGINE_SOURCE_DIR}/Net/Protocol/BaseNetProtocol.cpp"
		"${ENGINE_SOURCE_DIR}/System/CRC.cpp"
		"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
		## HACK:
		##   the engineSystemNet lib is compiled *without* -DUNIT_TEST
		##   it includes UDPConnection which depends on ConfigHandler
		##   in normal builds, but fails to link when used as part of
		##   UT so we compile it again
		"${ENGINE_SOURCE_DIR}/System/Net/UDPConnection.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/NullGlobalConfig.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Nullerrorhandler.cpp"
		${sources_engine_System_Threading}
		${test_Common_sources}
	)

	set(test_libs
		engineSystemNet
		${REALTIME_LIBRARY}
		${WINMM_LIBRARY}
		${WS2_32_LIBRARY}
		7zip
	)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")
	add_dependencies(test_UDPListener generateVersionFiles)
endif()

################################################################################
### ILog
	set(test_name ILog)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Log/TestILog.cpp"
			"${ENGINE_SOURCE_DIR}/System/Log/FileSink.cpp"
			"${ENGINE_SOURCE_DIR}/System/Log/OutputDebugStringSink.cpp"
			${test_Common_sources}
		)

	set(test_libs
			nowide::nowide
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")

################################################################################
### SyncedPrimitive
	set(test_name SyncedPrimitive)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Sync/TestSyncedPrimitive.cpp"
			"${ENGINE_SOURCE_DIR}/System/Sync/SyncChecker.cpp"
			${test_Catch_main}
		)

	set(test_libs
			""
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")

################################################################################
### RectangleOverlapHandler
	set(test_name RectangleOverlapHandler)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Misc/RectangleOverlapHandler.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/RectangleOverlapHandler.cpp"
			${test_Common_sources}
		)

	set(test_libs
			""
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG")

################################################################################
### CollisionMesh
	set(test_name CollisionMesh)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Misc/testCollisionMesh.cpp"
			"${ENGINE_SOURCE_DIR}/Sim/Misc/CollisionMesh.cpp"
			"${ENGINE_SOURCE_DIR}/Sim/Misc/SightShade.cpp"
			"${ENGINE_SOURCE_DIR}/System/Matrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Quaternion.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float4.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)

	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")

################################################################################
### Float3
	set(test_name Float3)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testFloat3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float4.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)

	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")

################################################################################
### Matrix44f
	set(test_name Matrix44f)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testMatrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Matrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Quaternion.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float4.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)

	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")

################################################################################
### Matrix44fRotation
	set(test_name Matrix44fRotation)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testRotationMatrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Matrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Quaternion.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float4.cpp"
			${test_Common_sources}
		)

	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")

################################################################################
### UnitIconProjection
	set(test_name UnitIconProjection)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rendering/testUnitIconProjection.cpp"
			"${ENGINE_SOURCE_DIR}/System/Matrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Quaternion.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float4.cpp"
			${test_Common_sources}
		)
	set(test_libs streflop ${WINMM_LIBRARY})
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")

################################################################################
### Transform
	set(test_name Transform)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testTransform.cpp"
			"${ENGINE_SOURCE_DIR}/System/Matrix44f.cpp"
			"${ENGINE_SOURCE_DIR}/System/Quaternion.cpp"
			"${ENGINE_SOURCE_DIR}/System/Transform.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			"${ENGINE_SOURCE_DIR}/System/float4.cpp"
			${test_Common_sources}
		)

	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")

################################################################################
### SpringTime
	set(test_name SpringTime)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Misc/testSpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)

	set(test_libs
			${REALTIME_LIBRARY}
			${WINMM_LIBRARY}
		)

	set(test_flags "-DNOT_USING_CREG -DBUILDING_AI")

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")


################################################################################
### BitwiseEnum
	set(test_name BitwiseEnum)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Misc/TestBitwiseEnum.cpp"
			${test_Catch_main}
		)

	set(test_libs
			""
		)

	# positive tests (should compile fine)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")
	add_dependencies(tests test_BitwiseEnum)

	# negative tests (must not compile)
	spring_test_compile_fail(testBitwiseEnum_fail1 ${test_src} "-DTEST1")
	spring_test_compile_fail(testBitwiseEnum_fail2 ${test_src} "-DTEST2")
	spring_test_compile_fail(testBitwiseEnum_fail3 ${test_src} "-DTEST3")


################################################################################
### FileSystem
	set(test_name FileSystem)
	set(test_src
			"${ENGINE_SOURCE_DIR}/System/FileSystem/FileSystem.cpp"
			"${ENGINE_SOURCE_DIR}/System/Platform/Misc.cpp"
			"${ENGINE_SOURCE_DIR}/System/CRC.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeUtil.cpp"
			"${ENGINE_SOURCE_DIR}/System/Sync/SHA512.cpp"
			"${ENGINE_SOURCE_DIR}/System/StringUtil.cpp"
			"${ENGINE_SOURCE_DIR}/Game/GameVersion.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/FileSystem/TestFileSystem.cpp"
			${test_Common_sources}
		)
	set(test_libs
			7zip
			nowide::nowide
		)
	if (WIN32)
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Win/WinVersion.cpp")
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Win/Hardware.cpp")

		list(APPEND test_libs ${IPHLPAPI_LIBRARY})
	else (WIN32)
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Linux/Hardware.cpp")
	endif (WIN32)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")
	add_dependencies(test_${test_name} generateVersionFiles)
	include_directories("${ENGINE_SOURCE_DIR}/lib")
################################################################################
### FileFilter
	set(test_name FileFilter)
	set(test_src
			"${ENGINE_SOURCE_DIR}/System/FileSystem/FileFilter.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/FileSystem/TestFileFilter.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP")
################################################################################
### GameDataFiles
	set(test_name GameDataFiles)
	set(test_src
			"${ENGINE_SOURCE_DIR}/System/FileSystem/GameDataFiles.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/FileSystem/TestGameDataFiles.cpp"
			${test_Common_sources}
		)
	set(test_libs
			nowide::nowide
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DNOT_USING_STREFLOP")
################################################################################
### LuaSocketRestrictions
	set(test_name LuaSocketRestrictions)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/lib/luasocket/TestRestriction.cpp"
			"${ENGINE_SOURCE_DIR}/lib/luasocket/src/restrictions.cpp"
			${test_Common_sources}
		)

	set(test_libs
			""
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DTEST")

################################################################################
### DemoFileExtension
	set(test_name DemoFileExtension)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/LoadSave/testDemoFileExtension.cpp"
			"${ENGINE_SOURCE_DIR}/System/LoadSave/DemoFileExtension.cpp"
			"${ENGINE_SOURCE_DIR}/System/Config/ConfigVariable.cpp"
			"${ENGINE_SOURCE_DIR}/System/StringUtil.cpp"
			${test_Common_sources}
		)

	find_package_static(ZLIB 1.2.7 REQUIRED)

	set(test_libs
			ZLIB::ZLIB
		)

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")

################################################################################
### ReplayInfo
	set(test_name ReplayInfo)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/LoadSave/testReplayInfo.cpp"
			"${ENGINE_SOURCE_DIR}/System/LoadSave/ReplayInfo.cpp"
			"${ENGINE_SOURCE_DIR}/Game/GameData.cpp"
			"${ENGINE_SOURCE_DIR}/Game/GameVersion.cpp"
			"${ENGINE_SOURCE_DIR}/System/Net/PackPacket.cpp"
			"${ENGINE_SOURCE_DIR}/System/Net/RawPacket.cpp"
			"${ENGINE_SOURCE_DIR}/System/Net/UnpackPacket.cpp"
			"${ENGINE_SOURCE_DIR}/System/StringUtil.cpp"
			"${ENGINE_SOURCE_DIR}/System/Sync/SHA512.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Nullerrorhandler.cpp"
			${test_Common_sources}
		)

	# StringUtil leaves its zlib calls, which GameData makes, out of the unit tests.
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-UUNIT_TEST -DNOT_USING_CREG -DNOT_USING_STREFLOP")
	add_dependencies(test_${test_name} generateVersionFiles)

	if    (NOT NO_CREG)
################################################################################
### CREG
		add_test(NAME testCreg COMMAND ${CMAKE_BINARY_DIR}/spring-headless${CMAKE_EXECUTABLE_SUFFIX} --test-creg)

### CREG LoadSave
		set(test_name LoadSave)
		set(test_src
				"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/LoadSave/testCregLoadSave.cpp"
				"${ENGINE_SOURCE_DIR}/System/creg/Serializer.cpp"
				"${ENGINE_SOURCE_DIR}/System/creg/VarTypes.cpp"
				"${ENGINE_SOURCE_DIR}/System/creg/creg.cpp"
				${test_Common_sources}
			)

		set(test_libs
				""
			)

		add_spring_test(${test_name} "${test_src}" "${test_libs}" -"DTEST")
###
################################################################################
	endif (NOT NO_CREG)

################################################################################
### UnitSync
	set(test_name UnitSync)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/unitsync/testUnitSync.cpp"
			"${ENGINE_SOURCE_DIR}/Lua/LuaMemPool.cpp"
			## -DUNITSYNC is not passed onto VFS code, which references globalConfig
			"${ENGINE_SOURCE_DIR}/System/GlobalConfig.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)

	set(test_libs
			${CMAKE_DL_LIBS}
			unitsync
			${LZMA_LIBRARY}
		)

	set(test_flags "-DUNITSYNC")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)
	add_dependencies(test_${test_name} springcontent.sdz)
	set_tests_properties(test${test_name} PROPERTIES ENVIRONMENT "SPRING_ISOLATED=${CMAKE_BINARY_DIR}")

################################################################################
### Snapshot mailbox
	set(test_name SimRenderMailbox)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testSimRenderMailbox.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### What a slow frame's report says
	set(test_name FrameStall)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testFrameStall.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### The frame rate limit's schedule
	set(test_name FramePacer)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rendering/testFramePacer.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### Where a player's loading stands, for those who wait for it
	set(test_name LoadReport)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Net/testLoadReport.cpp"
			"${ENGINE_SOURCE_DIR}/Game/LoadingState.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### What a server takes from a client: bad packets, and settings that differ from the host's
	set(test_name ClientInput)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Net/testClientPacketCheck.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Net/testSyncSettings.cpp"
			"${ENGINE_SOURCE_DIR}/Net/ClientPacketCheck.cpp"
			"${ENGINE_SOURCE_DIR}/Net/SyncSettings.cpp"
			"${ENGINE_SOURCE_DIR}/Net/Protocol/BaseNetProtocol.cpp"
			"${ENGINE_SOURCE_DIR}/Game/GameVersion.cpp"
			"${ENGINE_SOURCE_DIR}/Game/Players/PlayerStatistics.cpp"
			"${ENGINE_SOURCE_DIR}/Sim/Misc/TeamStatistics.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "engineSystemNet;${REALTIME_LIBRARY};${WINMM_LIBRARY};${WS2_32_LIBRARY}"
		"-DNOT_USING_CREG -DNOT_USING_STREFLOP")
	add_dependencies(test_ClientInput generateVersionFiles)

################################################################################
### When a match starts without players who have not loaded
	set(test_name StartVote)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Net/testStartVote.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### Draw clock
	set(test_name SimRenderClock)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testSimRenderClock.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### Recording's draws of one simulation frame
	set(test_name VideoSubframes)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Game/testVideoSubframes.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### ThreadPool
	set(test_name ThreadPool)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testThreadPool.cpp"
			"${ENGINE_SOURCE_DIR}/System/Threading/ThreadPool.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/Platform/CpuID.cpp"
			"${ENGINE_SOURCE_DIR}/System/Platform/CpuTopologyCommon.cpp"
			"${ENGINE_SOURCE_DIR}/System/Platform/Threading.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	if (WIN32)
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Win/CpuTopology.cpp")
	else (WIN32)
		list(APPEND test_src "${ENGINE_SOURCE_DIR}/System/Platform/Linux/CpuTopology.cpp")
	endif (WIN32)
	set(test_libs
			${WINMM_LIBRARY}
		)
	if ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "Clang" AND
            NOT (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD") AND
            NOT (CMAKE_SYSTEM_NAME STREQUAL "OpenBSD"))
		list(APPEND test_libs atomic)
	endif()
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DTHREADPOOL -DUNITSYNC")



################################################################################
### Mutex
	set(test_name Mutex)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/other/testMutex.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)

	set(test_libs
			${WINMM_LIBRARY}
			${WS2_32_LIBRARY}
		)

	set(test_flags "-DNOT_USING_CREG -DBUILDING_AI")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")

################################################################################
### QueuedBuildOverlap
	set(test_name QueuedBuildOverlap)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Misc/testQueuedBuildOverlap.cpp"
			"${ENGINE_SOURCE_DIR}/Sim/Units/QueuedBuildOverlap.cpp"
			${test_Common_sources}
		)

	set(test_libs "")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

################################################################################
### Ellipsoid
	set(test_name Ellipsoid)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Misc/testEllipsoid.cpp"
			${test_Common_sources}
		)
	set(test_libs
			streflop
		)
	set(test_flags "-DNOT_USING_CREG -DBUILDING_AI")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")

################################################################################
### QuadField
	set(test_name VisibleGridQuery)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Misc/testVisibleGridQuery.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")

	set(test_name QuadField)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Misc/testQuadField.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Sim/Misc/testNearestUnitQuery.cpp"
			"${ENGINE_SOURCE_DIR}/Sim/Misc/QuadField.cpp"
			"${ENGINE_SOURCE_DIR}/System/MemoryOverride.cpp"
			"${ENGINE_SOURCE_DIR}/System/float3.cpp"
			${test_Common_sources}
		)
	set(test_libs
			""
		)
	set(test_flags "-DNOT_USING_CREG -DBUILDING_AI")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")

################################################################################
### SQRT
	set(test_name SQRT)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testSQRT.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)
	set(test_flags "-DNOT_USING_CREG -DBUILDING_AI")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")

################################################################################
### ClampRad
	set(test_name ClampRad)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testClampRad.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/TimeProfiler.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			streflop
			${WINMM_LIBRARY}
		)
	set(test_flags "-DNOT_USING_CREG -DBUILDING_AI")
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")

################################################################################
### EventClient
	set(test_name EventClient)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/EventClient.cpp"
			${test_Common_sources}
		)
	set(test_libs
			""
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")

################################################################################
### RmlNativeElementRect
# The Rml tests link the system PNG and zlib, which the Windows cross-build libraries lack.
find_package(PNG QUIET)
find_package(ZLIB QUIET)
if (PNG_FOUND AND ZLIB_FOUND)

	set(test_name RmlNativeElementRect)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestNativeElementRect.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/RmlNativeApiBackendStub.cpp"
			"${ENGINE_SOURCE_DIR}/NativeInterface/api/RmlUi.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
			lua
			smmalloc
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")
	# RmlUi.cpp includes the RmlUi backend header, which includes SDL.
	target_link_libraries(test_${test_name} SDL2::SDL2 ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### RmlNativeDocumentLifetime
	set(test_name RmlNativeDocumentLifetime)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestNativeDocumentLifetime.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/RmlNativeApiBackendStub.cpp"
			"${ENGINE_SOURCE_DIR}/NativeInterface/api/RmlUi.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
			lua
			smmalloc
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")
	target_link_libraries(test_${test_name} SDL2::SDL2 ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### RmlNativeDataModel
	set(test_name RmlNativeDataModel)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestNativeDataModel.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestNativeDataModelBenchmark.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/RmlNativeApiBackendStub.cpp"
			"${ENGINE_SOURCE_DIR}/NativeInterface/api/RmlUi.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
			lua
			smmalloc
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")
	target_link_libraries(test_${test_name} SDL2::SDL2 ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)
	# This intentionally large Catch2 test exceeds GCC's variable-tracking
	# limit. Disable only that debug-info pass for this source; it does not
	# change the test's generated code or runtime checks.
	if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		set_source_files_properties(
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestNativeDataModel.cpp"
			PROPERTIES COMPILE_OPTIONS "-fno-var-tracking-assignments"
		)
	endif()

################################################################################
### RmlNativeCallbackLifetime
	set(test_name RmlNativeCallbackLifetime)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestNativeCallbackLifetime.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/RmlNativeApiBackendStub.cpp"
			"${ENGINE_SOURCE_DIR}/NativeInterface/api/RmlUi.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
			lua
			smmalloc
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")
	target_link_libraries(test_${test_name} SDL2::SDL2 ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### RmlSolLuaPluginShutdown
	set(test_name RmlSolLuaPluginShutdown)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestSolLuaPluginShutdown.cpp"
			"${ENGINE_SOURCE_DIR}/Lua/LuaMemPool.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/SolLua/plugin/SolLuaDocument.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/SolLua/plugin/SolLuaEventListener.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/SolLua/plugin/SolLuaInstancer.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/SolLua/plugin/SolLuaPlugin.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
			lua
			smmalloc
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DBUILDING_AI")
	target_link_libraries(test_${test_name} ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/lua/include)

################################################################################
### RmlGameShaders
	set(test_name RmlGameShaders)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestGameShaders.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/Backends/RmlUi_GameShaders.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/Backends/RmlUi_PointerDispatch.cpp"
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")
	target_link_libraries(test_${test_name} ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### RmlAssetCaches
	set(test_name RmlAssetCaches)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestAssetCaches.cpp"
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")
	target_link_libraries(test_${test_name} ${FREETYPE_LIBRARY_RELEASE} PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### RmlFontEngineSelect
	set(test_name RmlFontEngineSelect)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rml/TestFontEngineSelect.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/Fonts/FontEngineSelect.cpp"
			"${ENGINE_SOURCE_DIR}/Rml/Fonts/FontEngineDistanceField.cpp"
			${test_Common_sources}
		)
	set(test_libs
			rmlui_core
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "-DNOT_USING_CREG -DNOT_USING_STREFLOP -DBUILDING_AI")
	# The distance-field engine calls FreeType itself; resolved as rts/builds/legacy does.
	find_freetype_hack()
	find_package_static(Freetype 2.8.1 REQUIRED)
	target_link_libraries(test_${test_name} Freetype::Freetype PNG::PNG ZLIB::ZLIB)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)
endif (PNG_FOUND AND ZLIB_FOUND)

################################################################################
### SerializeLuaState
	set(test_name SerializeLuaState)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testSerializeLuaState.cpp"
			"${ENGINE_SOURCE_DIR}/Lua/LuaMemPool.cpp"
			"${ENGINE_SOURCE_DIR}/System/Misc/SpringTime.cpp"
			"${ENGINE_SOURCE_DIR}/System/creg/Serializer.cpp"
			"${ENGINE_SOURCE_DIR}/System/creg/VarTypes.cpp"
			"${ENGINE_SOURCE_DIR}/System/creg/SerializeLuaState.cpp"
			"${ENGINE_SOURCE_DIR}/System/creg/creg.cpp"
			${sources_engine_System_Threading}
			${test_Common_sources}
		)
	set(test_libs
			lua
			headlessStubs
			smmalloc
		)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/lua/include)

################################################################################
### DefinitionTables, ClientSetup: with the engine's parsers as unitsync builds them
	# for the static minizip, so after it; found later than tools/unitsync is configured
	target_link_libraries(unitsyncEngine PUBLIC ${LZMA_LIBRARY})

	set(test_name DefinitionTables)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Lua/testDefinitionTables.cpp"
			"${ENGINE_SOURCE_DIR}/Lua/LuaTableJson.cpp"
			"${ENGINE_SOURCE_DIR}/System/GlobalConfig.cpp"
			${test_Catch_main}
		)
	set(test_flags "-DUNITSYNC -DNOT_USING_CREG -DHEADLESS -DNO_SOUND")
	add_spring_test(${test_name} "${test_src}" "unitsyncEngine" "${test_flags}")

	set(test_name ClientSetup)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Game/testClientSetup.cpp"
			"${ENGINE_SOURCE_DIR}/Game/ClientSetup.cpp"
			"${ENGINE_SOURCE_DIR}/System/GlobalConfig.cpp"
			${test_Catch_main}
		)
	add_spring_test(${test_name} "${test_src}" "unitsyncEngine" "${test_flags}")
	target_include_directories(test_${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

################################################################################
### WatchdogDump: the stack dump of a hang, on the platforms that signal a thread for its stack
if (UNIX AND NOT APPLE)
	find_package_static(Libunwind 1.4.0 REQUIRED)
	set(test_name WatchdogDump)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/testWatchdogDump.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Nullerrorhandler.cpp"
			"${ENGINE_SOURCE_DIR}/System/GlobalConfig.cpp"
			"${ENGINE_SOURCE_DIR}/System/Platform/Watchdog.cpp"
			"${ENGINE_SOURCE_DIR}/System/Platform/Linux/CrashHandler.cpp"
			${test_Catch_main}
		)
	add_spring_test(${test_name} "${test_src}" "unitsyncEngine;libunwind::libunwind" "${test_flags}")
	target_include_directories(test_${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
endif()

################################################################################
### HeldButtons, DownloadQueue, ActiveQueries: headers alone
	set(test_name HeldButtons)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Game/testHeldButtons.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "")

	set(test_name DownloadQueue)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Lua/testDownloadQueue.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "")

	set(test_name ActiveQueries)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/engine/Rendering/testActiveQueries.cpp"
			${test_Common_sources}
		)
	add_spring_test(${test_name} "${test_src}" "" "")

################################################################################
### MemPoolTypes
	set(test_name MemPoolTypes)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/other/testMemPoolTypes.cpp"
			${test_Common_sources}
		)
	set(test_libs
		smmalloc
	)
	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")
	target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### BenchmarkMemPoolTypes
	set(test_name benchmarkMemPoolTypes)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/other/benchmarkMemPoolTypes.cpp"
			${test_Common_sources}
		)
	set(test_libs
			benchmark
		)

	# add_spring_test(${test_name} "${test_src}" "${test_libs}" "${test_flags}")
	# target_include_directories(test_${test_name} PRIVATE ${ENGINE_SOURCE_DIR}/lib/)

################################################################################
### BenchmarkMimalloc
	set(test_name Mimalloc)
	set(test_src
			"${CMAKE_CURRENT_SOURCE_DIR}/other/benchmarkMimalloc.cpp"
			${test_Common_sources}
		)
	set(test_libs
			""
		)
	if (USE_MIMALLOC)
		list(APPEND test_libs mimalloc-static)
	endif()

	add_spring_test(${test_name} "${test_src}" "${test_libs}" "")
	if (USE_MIMALLOC)
		target_compile_definitions(test_${test_name} PRIVATE USE_MIMALLOC)
	endif()

################################################################################


add_subdirectory(headercheck)
