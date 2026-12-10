# Two copies of a library that both use the namespace YAML, linked into one
# program from static libraries: the situation of CECE's yaml-cpp beside the
# yaml-cpp inside a static libesmf.a. Built by tests/test_scripts.py.
#
#   yaml-cpp     stands in for the yaml-cpp CECE builds: the target the file
#                under test is applied to
#   inside_esmf  stands in for libesmf.a: its own copy, compiled without any
#                knowledge of CECE
#   consumer     uses both, as the NUOPC cap's executable does
#
#   CECE_TEST_NAMESPACE_FILE  cmake/CeceYamlCppNamespace.cmake
#   CECE_YAML_CPP_NAMESPACE   the namespace to give CECE's copy; empty leaves
#                             both copies in YAML, and the link then fails
cmake_minimum_required(VERSION 3.20)
project(cece_yaml_cpp_namespace LANGUAGES CXX)

add_library(yaml-cpp STATIC cece_copy.cpp)
target_include_directories(yaml-cpp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(inside_esmf STATIC esmf_copy.cpp)

include("${CECE_TEST_NAMESPACE_FILE}")
cece_isolate_yaml_cpp(yaml-cpp)

add_executable(consumer consumer.cpp)
target_link_libraries(consumer PRIVATE yaml-cpp inside_esmf)
