cmake_minimum_required(VERSION 3.21)

# the version number: the VERSION file, nowhere else
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" DG_VERSION LIMIT_COUNT 1)
string(STRIP "${DG_VERSION}" DG_VERSION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
project(DeliriumGate VERSION ${DG_VERSION}.0.0 LANGUAGES CXX)

if("${PROJECT_SOURCE_DIR}" STREQUAL "${PROJECT_BINARY_DIR}")
	message(FATAL_ERROR "in-source builds are not allowed")
endif()

# CommonLibSSE-NG 16.2.0 source tree (supports 1.5.97, 1.6.1170, 1.7.99 and 1.7.104)
if(DEFINED ENV{CommonLibSSEPath_NG} AND IS_DIRECTORY "$ENV{CommonLibSSEPath_NG}")
	set(COMMONLIB_DIR "$ENV{CommonLibSSEPath_NG}")
else()
	set(COMMONLIB_DIR "C:/dllmaker/CommonLibSSE-NG")
endif()
message(STATUS "Using CommonLibSSE-NG from: ${COMMONLIB_DIR}")

set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_PATCH_SAFETY OFF CACHE BOOL "" FORCE)

add_subdirectory("${COMMONLIB_DIR}" CommonLibSSE EXCLUDE_FROM_ALL)

# MinHook: inline hooks on Skyrim Delirium's core DLL
find_package(minhook CONFIG REQUIRED)

add_library(${PROJECT_NAME} SHARED
	src/Main.cpp
	src/Settings.cpp
	src/Rules.cpp
	src/Core.cpp
	src/Watch.cpp
	src/DeathCheck.cpp
	src/KillMoveWatch.cpp
	src/TwitchWatch.cpp
	src/FrostGate.cpp
	src/GetUpFix.cpp
	src/KnockFix.cpp
	src/LoadGuard.cpp
	src/StandBodies.cpp
	src/MeshWatch.cpp
	src/PCH.h
	src/GameCalls.h
	src/Settings.h
	src/Rules.h
	src/Core.h
	src/Watch.h
	src/DeathCheck.h
	src/KillMoveWatch.h
	src/TwitchWatch.h
	src/FrostGate.h
	src/KnockFix.h
	src/LoadGuard.h
	src/StandBodies.h
	src/MeshWatch.h
)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)

target_include_directories(${PROJECT_NAME}
	PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(${PROJECT_NAME}
	PRIVATE
		UNICODE
		_UNICODE
		NOMINMAX
		WIN32_LEAN_AND_MEAN
		DG_VERSION=${DG_VERSION}
)

target_compile_options(${PROJECT_NAME}
	PRIVATE
		/permissive-
		/Zc:preprocessor
		/EHsc
		/utf-8
		/MP
		$<$<CONFIG:Release>:/Zi>
)

target_link_options(${PROJECT_NAME}
	PRIVATE
		$<$<CONFIG:Release>:/DEBUG:FULL /OPT:REF /OPT:ICF /INCREMENTAL:NO>
)

target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)

target_link_libraries(${PROJECT_NAME} PRIVATE CommonLibSSE::CommonLibSSE minhook::minhook)

# No automatic copy: the finished DLL and PDB stay in build\Release\
