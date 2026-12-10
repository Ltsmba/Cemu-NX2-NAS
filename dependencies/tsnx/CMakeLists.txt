# Tailscale engine: the Rust core plus the C/C++ driver and runtime layer.
#
# The core (libtsnx_ffi.a) is a prebuilt staticlib -- Cemu's build is CMake +
# devkitA64 and does not drive Cargo. See README.md in this folder for how it is built.
#
# The driver and runtime are vendored SOURCES from tailscale-nx
# (native/driver, native/runtime), compiled here. They are C and C++ respectively,
# which is why this directory enables C: Cemu's own project() is C++-only, and
# dependencies/ih264d/CMakeLists.txt sets the same precedent per-dependency.
#
# Everything is optional -- a tree without dependencies/tsnx/ still configures.

set(TSNX_DIR "${CMAKE_CURRENT_LIST_DIR}")

if(NOT EXISTS "${TSNX_DIR}/lib/libtsnx_ffi.a")
	message(STATUS "Tailscale: no dependencies/tsnx/lib/libtsnx_ffi.a -- skipping")
	return()
endif()

enable_language(C)

# The build time in Unix seconds. tsnx_app.c #errors without it, and
# main.c uses it to sanity-check the console clock: a network time is
# only trusted if it is LATER than the build. Take it from CMake's own
# clock so a rebuild refreshes it.
string(TIMESTAMP TSNX_BUILD_UNIX %s)
add_compile_definitions(TSNX_BUILD_UNIX=${TSNX_BUILD_UNIX})

# The prebuilt Rust core. Imported here rather than in
# cmake/switch/SwitchDependencies.cmake so that all tsnx knowledge lives in one
# place, and so the optional guard above wraps it.
add_library(tsnx::tsnx STATIC IMPORTED GLOBAL)
set_target_properties(tsnx::tsnx PROPERTIES
	IMPORTED_LOCATION "${TSNX_DIR}/lib/libtsnx_ffi.a"
	INTERFACE_INCLUDE_DIRECTORIES "${TSNX_DIR}/include")

# The portable socket driver and the console's TLS service. C, because that is
# what upstream ships: tsnx_driver.h is extern "C" and the .c files rely on C
# semantics (implicit void* conversions among them).
add_library(tsnx_driver STATIC
	"${TSNX_DIR}/src/tsnx_driver.c"
	"${TSNX_DIR}/src/tsnx_ssl.c"
	"${TSNX_DIR}/src/tsnx_dns.c"
	"${TSNX_DIR}/src/tsnx_app.c"
	"${TSNX_DIR}/src/tsnx_drop.c")
target_include_directories(tsnx_driver PUBLIC "${TSNX_DIR}/include")
target_link_libraries(tsnx_driver PUBLIC tsnx::tsnx)
# -Wno-unused-function: upstream ships the same file for host and Switch, and
# some helpers are only used on one of them.
target_compile_options(tsnx_driver PRIVATE -Wno-unused-function)

# The engine-on-its-own-thread wrapper. C++20, matching Cemu.
# vsock.cpp is runtime.cpp's peer: the runtime calls VSock::SetRoutes.
add_library(tsnx_runtime STATIC
	"${TSNX_DIR}/src/runtime.cpp"
	"${TSNX_DIR}/src/vsock.cpp"
	# The socket virtualization layer: upstream's interpose shim, vendored and
	# adapted for the Switch (there is no LD_PRELOAD there, so Cemu's code reaches
	# the wrappers through a header instead). It needs vsock.hpp, which lives in
	# src/, so it belongs to this target rather than tsnx_driver.
	"${TSNX_DIR}/src/tsnx_interpose.cpp")
target_include_directories(tsnx_runtime PUBLIC "${TSNX_DIR}/include")
target_link_libraries(tsnx_runtime PUBLIC tsnx_driver)
# tsnx_posix_fs is host-only (tsnd_drop.h guards it with
# #ifndef __SWITCH__); on the Switch the embedder supplies its own
# TsnxFs. Cemu does not use Taildrop yet, so compile that branch out.
target_compile_definitions(tsnx_runtime PRIVATE TSNX_NO_POSIX_FS)

set_target_properties(tsnx_runtime PROPERTIES
	CXX_STANDARD 20
	CXX_STANDARD_REQUIRED ON)

message(STATUS "Tailscale: driver + runtime enabled (${TSNX_DIR})")

# Stage the Rust archive and the headers into the build tree, so the launcher's
# Makefile can find everything under one path (SWITCH2_CORE_BUILD) instead of
# needing a second variable for Cemu's source tree. The launcher links these
# archives rather than recompiling them.
set(TSNX_STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/staged")
add_custom_target(tsnx_stage ALL
	COMMAND ${CMAKE_COMMAND} -E make_directory "${TSNX_STAGE_DIR}/lib"
	COMMAND ${CMAKE_COMMAND} -E make_directory "${TSNX_STAGE_DIR}/include"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		"${TSNX_DIR}/lib/libtsnx_ffi.a" "${TSNX_STAGE_DIR}/lib/libtsnx_ffi.a"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${TSNX_DIR}/include" "${TSNX_STAGE_DIR}/include"
	BYPRODUCTS "${TSNX_STAGE_DIR}/lib/libtsnx_ffi.a"
	COMMENT "Tailscale: staging the engine archive and headers for the launcher")
add_dependencies(tsnx_runtime tsnx_stage)

