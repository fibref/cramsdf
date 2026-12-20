cmake_minimum_required (VERSION 3.10)

# Enable Edit and Continue support for MSVC.
if (POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<IF:$<AND:$<C_COMPILER_ID:MSVC>,$<CXX_COMPILER_ID:MSVC>>,$<$<CONFIG:Debug,RelWithDebInfo>:EditAndContinue>,$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>>")
endif()

project("cramsdf")

add_library(cramsdf SHARED "cramsdf.cpp" "cramsdf.h")

set_target_properties(cramsdf PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_include_directories(cramsdf PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

if (CMAKE_VERSION VERSION_GREATER 3.12)
  set_property(TARGET cramsdf PROPERTY CXX_STANDARD 20)
endif()

option(CRAMSDF_BUILD_TESTBED "Build the 3D testbed application" ON)
if (CRAMSDF_BUILD_TESTBED)
  add_subdirectory(testbed)
endif()
