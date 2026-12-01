# Cross-compile for Windows x64 from Linux with clang-cl and lld-link against
# an `xwin splat` of the MSVC CRT and Windows SDK (XWIN_DIR, default
# ~/.local/share/xwin).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

if (DEFINED ENV{XWIN_DIR})
    set(XWIN_DIR "$ENV{XWIN_DIR}")
else()
    set(XWIN_DIR "$ENV{HOME}/.local/share/xwin")
endif()
if (NOT EXISTS "${XWIN_DIR}/crt/include")
    message(FATAL_ERROR "no xwin splat at ${XWIN_DIR}: run `xwin --accept-license splat --output ${XWIN_DIR}`")
endif()

set(CMAKE_C_COMPILER clang-cl)
set(CMAKE_CXX_COMPILER clang-cl)
set(CMAKE_LINKER lld-link)
set(CMAKE_AR llvm-lib)
set(CMAKE_RC_COMPILER llvm-rc)
set(CMAKE_MT llvm-mt)
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)

set(_xwin_flags
    "/imsvc${XWIN_DIR}/crt/include"
    "/imsvc${XWIN_DIR}/sdk/include/ucrt"
    "/imsvc${XWIN_DIR}/sdk/include/um"
    "/imsvc${XWIN_DIR}/sdk/include/shared"
    "/imsvc${XWIN_DIR}/sdk/include/winrt")
list(JOIN _xwin_flags " " _xwin_flags)
set(CMAKE_C_FLAGS_INIT "${_xwin_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_xwin_flags}")

set(_xwin_libpath
    "/libpath:${XWIN_DIR}/crt/lib/x86_64"
    "/libpath:${XWIN_DIR}/sdk/lib/um/x86_64"
    "/libpath:${XWIN_DIR}/sdk/lib/ucrt/x86_64")
list(JOIN _xwin_libpath " " _xwin_libpath)
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_xwin_libpath}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_xwin_libpath}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_xwin_libpath}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# xwin ships no debug CRT and the guest has no VC redist: the static release
# CRT in every configuration.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
