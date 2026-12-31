cmake_minimum_required(VERSION 3.24)
project(openal-soft_cpp LANGUAGES C CXX)

include(FetchContent)
include(GNUInstallDirs)
FetchContent_Declare(openal_soft
    GIT_REPOSITORY https://github.com/kcat/openal-soft.git
    GIT_TAG        1.25.2 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
    PATCH_COMMAND  ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch-openal-soft.cmake
)
# The static library only: no programs, examples, installed data files or legacy EAX (an old Windows game API).
# OpenAL Soft compiles itself as C++20 whatever CMAKE_CXX_STANDARD says; its headers are plain C.
set(LIBTYPE STATIC)
set(ALSOFT_UTILS OFF)
set(ALSOFT_EXAMPLES OFF)
set(ALSOFT_TESTS OFF)
set(ALSOFT_INSTALL OFF)
set(ALSOFT_INSTALL_CONFIG OFF)
set(ALSOFT_INSTALL_HRTF_DATA OFF) # the default HRTF data is compiled in
set(ALSOFT_INSTALL_AMBDEC_PRESETS OFF)
set(ALSOFT_EAX OFF)
set(ALSOFT_ENABLE_MODULES OFF) # on with some generators only, and then the modules would have to be installed too
set(ALSOFT_UPDATE_BUILD_VERSION OFF) # runs git in every build
set(HAVE_WFUNCTION_EFFECTS OFF) # a Clang diagnostic that upstream makes an error; Clang 21 with libstdc++ 15 trips it
FetchContent_MakeAvailable(openal_soft)

# `cmake --build --parallel` with Makefiles is `make -j`: it starts all ~95 files of OpenAL Soft at once, at 0.5 GB or
# more each, and the system kills the build. So one compiler per core here, as Ninja does by itself.
find_program(FLOCK flock)
if(CMAKE_GENERATOR STREQUAL "Unix Makefiles" AND FLOCK)
    cmake_host_system_information(RESULT cores QUERY NUMBER_OF_LOGICAL_CORES)
    set_property(TARGET OpenAL PROPERTY CXX_COMPILER_LAUNCHER # the variable: the user's own launcher, e.g. ccache
        sh ${CMAKE_CURRENT_SOURCE_DIR}/cmake/compile-slot.sh ${cores} ${CMAKE_CXX_COMPILER_LAUNCHER})
endif()

# Its export names <prefix>/include/AL, which we do not install: the headers go to a subdirectory (below).
set_property(TARGET OpenAL PROPERTY INTERFACE_INCLUDE_DIRECTORIES
    $<BUILD_INTERFACE:${openal_soft_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/openal-soft_cpp>)

# OpenAL Soft skips each sound system whose development files are missing, so a Linux build can end up
# with none and still succeed. OSS does not count: its header comes with glibc, the devices do not.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    get_directory_property(OPENAL_BACKENDS DIRECTORY ${openal_soft_SOURCE_DIR} DEFINITION BACKENDS)
    if(NOT OPENAL_BACKENDS MATCHES "PipeWire|PulseAudio|ALSA|JACK|SndIO|PortAudio|SDL")
        message(WARNING "OpenAL Soft is built without any Linux sound system, so it cannot play through a "
            "sound card: openal::Device::open() will fail, only openal::LoopbackDevice works. Install the "
            "development files and configure again, e.g. on Debian/Ubuntu: "
            "apt install libpipewire-0.3-dev libpulse-dev libasound2-dev")
    endif()
endif()

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

add_library(openal-soft_cpp INTERFACE)
add_library(openal-soft_cpp::openal-soft_cpp ALIAS openal-soft_cpp) # same name as after find_package
target_include_directories(openal-soft_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # openal-soft_cpp/ first: our AL/*.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/openal-soft_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(openal-soft_cpp INTERFACE OpenAL)
target_compile_features(openal-soft_cpp INTERFACE cxx_std_17)
# Declares the extension functions, also when a user's file includes <AL/alext.h> before our header.
target_compile_definitions(openal-soft_cpp INTERFACE AL_ALEXT_PROTOTYPES)

# cmake --install, then find_package(openal-soft_cpp CONFIG) + openal-soft_cpp::openal-soft_cpp.
install(FILES include/openal.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# OpenAL's headers, library and the stand-ins in subdirectories, so they never overwrite another
# package's copy of the same files (a system OpenAL installs AL/al.h and libopenal too).
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/openal-soft_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/openal-soft_cpp/nonstd)
install(TARGETS openal-soft_cpp OpenAL EXPORT openal-soft_cpp-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/openal-soft_cpp
    FILE_SET public_headers DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/openal-soft_cpp)
install(EXPORT openal-soft_cpp-targets NAMESPACE openal-soft_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/openal-soft_cpp)
install(FILES cmake/openal-soft_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/openal-soft_cpp)

enable_testing()
add_executable(openal_test test/openal_test.cpp)
target_link_libraries(openal_test PRIVATE openal-soft_cpp)
add_test(NAME openal_test COMMAND openal_test)
