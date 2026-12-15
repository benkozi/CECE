# The namespace of the yaml-cpp that CECE builds itself (from extern/yaml-cpp,
# or fetched). Included from CECE's top CMakeLists.txt; it defines
#
#   CECE_YAML_CPP_NAMESPACE        the name, a cache entry: cece_yaml
#   cece_isolate_yaml_cpp(target)  compiles the target, and everything that
#                                  links it, with that name in place of YAML
#
# ESMF carries a copy of yaml-cpp of its own (src/prologue/yaml-cpp, an older
# release) in the namespace YAML, and a static libesmf.a holds its objects. A
# program linked from static libraries against that archive and against a
# second yaml-cpp has two definitions of the same symbols: the link stops with
# "multiple definition of `YAML::Tag::Tag(YAML::Token const&)'", or it passes,
# depending on which archive members the linker happens to take, and then a
# call may land in the copy the caller's headers do not describe. A host model
# that links ESMF statically, as the UFS weather model does, is that program.
#
# yaml-cpp has no option for its namespace, so the name is replaced by the
# preprocessor: YAML=<name> as a PUBLIC compile definition of the target, which
# reaches the library's own sources and every target that links it. A source
# that includes yaml-cpp's headers without linking the target would keep the
# name YAML and fail to link, which is the wanted outcome. An installed
# yaml-cpp is left alone: it is not CECE's to rebuild.
#
# -DCECE_YAML_CPP_NAMESPACE= (empty) leaves the namespace as it is.
set(
  CECE_YAML_CPP_NAMESPACE
  "cece_yaml"
  CACHE STRING
  "Namespace of the yaml-cpp CECE builds itself, in place of YAML (empty: leave it as YAML)"
)

function(cece_isolate_yaml_cpp target)
  if(CECE_YAML_CPP_NAMESPACE STREQUAL "")
    message(STATUS "CECE yaml-cpp namespace: YAML (not kept apart from another copy)")
    return()
  endif()
  if(NOT CECE_YAML_CPP_NAMESPACE MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
    message(
      FATAL_ERROR
      "CECE_YAML_CPP_NAMESPACE is '${CECE_YAML_CPP_NAMESPACE}': it must be a C++ identifier, or empty."
    )
  endif()
  target_compile_definitions(${target} PUBLIC YAML=${CECE_YAML_CPP_NAMESPACE})
  message(STATUS "CECE yaml-cpp namespace: ${CECE_YAML_CPP_NAMESPACE}")
endfunction()
