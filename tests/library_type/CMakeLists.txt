# A stand-in for a host model that adds CECE with add_subdirectory, as the UFS
# weather model adds its components. Configured by tests/test_scripts.py, which
# reads the line the component prints; nothing is compiled.
#
#   CECE_TEST_LIBRARY_TYPE_FILE  cmake/CeceLibraryType.cmake
#   BUILD_SHARED_LIBS            the host's choice, when it makes one
cmake_minimum_required(VERSION 3.20)
project(cece_library_type_host LANGUAGES NONE)

add_subdirectory(component)
