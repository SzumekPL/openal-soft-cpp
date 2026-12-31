include(CMakeFindDependencyMacro)
find_dependency(Threads) # the static OpenAL links it
include("${CMAKE_CURRENT_LIST_DIR}/openal-soft_cpp-targets.cmake")
