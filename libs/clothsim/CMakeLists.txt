cmake_minimum_required(VERSION 3.19)
project(clothsim)

set(TARGET clothsim)
set(PUBLIC_HDR_DIR include)

# ==================================================================================================
# Sources and headers
# ==================================================================================================
set(PUBLIC_HDRS
        include/clothsim/Simulation.h
)

set(SRCS
        src/Simulation.cpp
)

# ==================================================================================================
# Include and target definitions
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})

add_library(${TARGET} STATIC ${PUBLIC_HDRS} ${SRCS})

target_link_libraries(${TARGET} PUBLIC math)

target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)

# ==================================================================================================
# Compiler flags
# ==================================================================================================
if (MSVC)
    target_compile_options(${TARGET} PRIVATE $<$<CONFIG:Release>:/fp:fast>)
else()
    # Keep -fno-finite-math-only: the divergence guard relies on std::isfinite.
    target_compile_options(${TARGET} PRIVATE $<$<CONFIG:Release>:-ffast-math -fno-finite-math-only>)
endif()

# ==================================================================================================
# Tests
# ==================================================================================================
if (FILAMENT_BUILD_TESTING AND NOT ANDROID AND NOT WASM AND NOT IOS)
    set(TARGET test_clothsim)
    add_executable(${TARGET} test/test_clothsim.cpp)
    target_link_libraries(${TARGET} PRIVATE clothsim gtest)
    set_target_properties(${TARGET} PROPERTIES FOLDER Tests)
endif()
