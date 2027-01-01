cmake_minimum_required(VERSION 3.20)

# The one place that holds the version. CMake takes digits only, so the rest stands in the label.
project(formula_gta VERSION 1.1.1 LANGUAGES CXX)
set(FORMULA_GTA_LABEL "-rc.1")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# race_ai.pdb tells which function a place in a crash.log is. It changes nothing in the code.
add_compile_options(/Zi)

include(sources.cmake)

add_library(race_ai_core STATIC ${race_ai_core_sources})
target_include_directories(race_ai_core PUBLIC core/include)
target_compile_options(race_ai_core PRIVATE /W4 /permissive-)

add_library(race_ai_probe_core STATIC ${race_ai_probe_core_sources})
target_include_directories(race_ai_probe_core PUBLIC probe/include core/include)
target_compile_options(race_ai_probe_core PRIVATE /W4 /permissive-)

add_library(race_ai SHARED ${race_ai_probe_sources})
target_include_directories(race_ai PRIVATE probe/src)
target_link_libraries(race_ai PRIVATE
  race_ai_probe_core race_ai_core psapi gdiplus gdi32 user32 shell32 winmm ole32 mfuuid)
target_link_options(race_ai PRIVATE /DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:race_ai.pdb)
target_compile_definitions(race_ai PRIVATE
  RACE_AI_PROBE_VERSION="${PROJECT_VERSION}${FORMULA_GTA_LABEL}"
  WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(race_ai PRIVATE /W4 /permissive- /EHsc)

enable_testing()
add_executable(race_ai_aerodynamics_tests tests/aerodynamics_tests.cpp)
target_link_libraries(race_ai_aerodynamics_tests PRIVATE race_ai_core)
target_compile_options(race_ai_aerodynamics_tests PRIVATE /W4 /permissive- /EHsc)
add_test(NAME race_ai_aerodynamics COMMAND race_ai_aerodynamics_tests)
