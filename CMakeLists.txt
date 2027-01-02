# =============================================================================
# Star Wars: Knights of the Old Republic - static recompilation host (32-bit, MSVC x86)
#
#   py -3 run_lift.py --all  # -> src/recomp/gen/  (needs work/functions.json)
#   build.cmd                # vcvarsall x86 + CMake + Ninja -> build/kotor.exe
#   build\kotor.exe --run --watchdog 60
# =============================================================================
cmake_minimum_required(VERSION 3.20)
project(kotor C)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: use build.cmd (vcvarsall x86)")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# The C runtime linked in: kotor.exe runs on a machine with no 32-bit VC++
# redistributable (a fresh test VM failed with STATUS_DLL_NOT_FOUND).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
file(GLOB GEN_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/recomp/gen/*.c")
if(NOT GEN_SOURCES)
  message(FATAL_ERROR "src/recomp/gen is empty -- run `py -3 run_lift.py --all` first")
endif()

add_executable(kotor
  src/runtime/host.c
  src/runtime/oracle.c
  src/runtime/input.c
  src/runtime/remaster.c
  ${PCRECOMP}/runtime/native32/native32.c
  ${PCRECOMP}/runtime/recomp32/image_loader.c
  ${PCRECOMP}/runtime/recomp32/recomp_trace.c
  ${GEN_SOURCES}
)
target_include_directories(kotor PRIVATE
  src/runtime src/recomp/gen ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
# RECOMP_RETADDR=0u: a stack imbalance during bring-up leaks a harmless 0, not
# 0xDEAD0000 into a size argument (forcecommander).
target_compile_definitions(kotor PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
                                     RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
# The game makes millions of virtual calls a second, and each was a binary
# search of 33000 functions. One thread at a time runs lifted code (native32's
# machine lock), which is what these caches ask for; the second needs clang.
# RECOMP_X87_RING: a push in float code no longer moves eight values.
# RECOMP_X87_LOCAL keeps that stack in C locals: all files under clang, four
# busy ones under cl, which does those in about a minute each at most, but was
# still on others after seven (one, 44). Time a file before adding it.
target_compile_definitions(kotor PRIVATE RECOMP_RESOLVE_CACHE=16384 RECOMP_X87_RING)
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  target_compile_definitions(kotor PRIVATE RECOMP_ICALL_SITE_CACHE RECOMP_X87_LOCAL)
else()
  foreach(n 0004 0007 0009 0010)
    set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/recomp/gen/recomp_${n}.c APPEND PROPERTY COMPILE_DEFINITIONS RECOMP_X87_LOCAL)
  endforeach()
endif()
# Linked high and not relocatable, so the guest's 0x00400000..0x00836000 is free.
target_link_options(kotor PRIVATE /BASE:0x60000000 /FIXED:NO /DYNAMICBASE:NO
                                /NXCOMPAT /LARGEADDRESSAWARE /MAP /STACK:0x1000000
                                /MANIFESTUAC:NO)
set(GEN_OPT "/O2" CACHE STRING "optimisation for the generated C")
set_source_files_properties(${GEN_SOURCES} PROPERTIES COMPILE_OPTIONS "/w;${GEN_OPT}")
set_source_files_properties(src/runtime/host.c src/runtime/oracle.c src/runtime/input.c
                            src/runtime/remaster.c PROPERTIES COMPILE_OPTIONS "/W3")
target_link_libraries(kotor PRIVATE user32 gdi32 kernel32 ole32 uuid dxguid shlwapi opengl32 winmm)
include(${PCRECOMP}/cmake/pcrecomp_present.cmake)
pcrecomp_present(kotor)

option(KOTOR_TRACE "record a ring buffer of lifted function entries" OFF)
if(KOTOR_TRACE)
  target_compile_definitions(kotor PRIVATE RECOMP_TRACE=1)
endif()
