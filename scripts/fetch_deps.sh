#!/usr/bin/env bash
##############################################################################
# Script: fetch_deps.sh
#
# Purpose: Fetch the sources of the dependencies CECE otherwise downloads at
#          configure time (the FetchContent fallbacks for Kokkos, Kokkos
#          Kernels and ArborX), so that CECE configures and builds where the
#          software stack lacks them and there is no network: an HPC compute
#          node. Run it once on a node that has the network (a login node).
#
# Usage: ./scripts/fetch_deps.sh [--prefix DIR] [--list]
#
# Options:
#   --prefix DIR  Where the sources go (default: <repository>/deps, which is
#                 gitignored and which CECE's CMakeLists.txt reads by itself)
#   --list        Print the table (name, repository, ref) and exit
#
# Output, in the prefix:
#   <name>/           a shallow checkout of each row at its ref
#   manifest.txt      name, repository, ref and the commit checked out
#   cece-deps.cmake   one FETCHCONTENT_SOURCE_DIR_<NAME> cache entry per row
#
# With the default prefix a configure needs no argument. With any other,
# pass `-C <prefix>/cece-deps.cmake` to cmake.
#
# A directory that is already at its ref is left alone, with no network call.
# A directory at another ref is an error: nothing is deleted that this run
# did not create. Requires bash and git, nothing else.
#
# Not fetched: what only the test suite needs (GTest, RapidCheck, the grid
# files, the Python test environment). See docs/users-guide.md.
##############################################################################

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
readonly SCRIPT_DIR REPO_ROOT
readonly DEFAULT_PREFIX="${REPO_ROOT}/deps"
readonly CACHE_FILE="cece-deps.cmake"
readonly MANIFEST="manifest.txt"
readonly WRITTEN_BY="CECE scripts/fetch_deps.sh"

# FetchContent name, repository, ref. Each ref is the GIT_TAG of the same name
# in CMakeLists.txt or extern/helm/libs/axis/CMakeLists.txt; with the sources
# fetched here those declarations are not read, so this table is what an
# offline build gets (tests/test_scripts.py keeps the two in step).
deps_table() {
  cat <<'EOF'
kokkos https://github.com/kokkos/kokkos.git 5.1.1
kokkos-kernels https://github.com/kokkos/kokkos-kernels.git 5.1.1
ArborX https://github.com/arborx/ArborX.git v2.1
EOF
}

# The submodules the build needs: the repository's own, not this script's to fetch.
readonly SUBMODULE_FILES="extern/yaml-cpp/CMakeLists.txt extern/helm/libs/axis/CMakeLists.txt"

usage() {
  sed -n '3,31p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

die() {
  echo "fetch_deps.sh: $*" >&2
  exit 1
}

# What this run created and has not finished: removed if the run fails.
in_progress=""
created_prefix=""
cleanup() {
  status=$?
  if [ "${status}" -ne 0 ]; then
    if [ -n "${in_progress}" ]; then
      rm -rf "${in_progress}"
    fi
    if [ -n "${created_prefix}" ]; then
      rmdir "${created_prefix}" 2>/dev/null || true
    fi
  fi
  exit "${status}"
}
trap cleanup EXIT

check_submodules() {
  for file in ${SUBMODULE_FILES}; do
    if [ ! -f "${REPO_ROOT}/${file}" ]; then
      die "submodule file ${file} is missing: run \`git submodule update --init --recursive\` in ${REPO_ROOT} first"
    fi
  done
}

# fetch_one <name> <repository> <ref>: <prefix>/<name> at exactly <ref>.
fetch_one() {
  name="$1"
  repository="$2"
  ref="$3"
  dir="${prefix}/${name}"

  if [ -e "${dir}" ]; then
    if [ ! -d "${dir}/.git" ]; then
      die "${dir} exists and was not created by this script: move it away, or pass another --prefix"
    fi
    have_ref="$(git -C "${dir}" config --local --get fetch-deps.ref || true)"
    have_commit="$(git -C "${dir}" config --local --get fetch-deps.commit || true)"
    head="$(git -C "${dir}" rev-parse --verify -q HEAD || true)"
    if [ "${have_ref}" = "${ref}" ] && [ -n "${head}" ] && [ "${head}" = "${have_commit}" ]; then
      echo "${name}: already at ${ref} (${head})"
      return
    fi
    die "${dir} is at ${have_ref:-an unrecorded ref} (${head:-no commit}), and the table wants ${ref}: remove the directory and run again (this script deletes nothing it did not create in the same run)"
  fi

  echo "${name}: fetching ${ref} from ${repository}"
  in_progress="${dir}"
  git init -q "${dir}"
  git -C "${dir}" remote add origin "${repository}"
  # The same three steps serve a tag and a commit, and fetch that one ref only.
  git -C "${dir}" fetch -q --depth 1 origin "${ref}"
  git -C "${dir}" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD
  git -C "${dir}" config --local fetch-deps.ref "${ref}"
  git -C "${dir}" config --local fetch-deps.commit "$(git -C "${dir}" rev-parse HEAD)"
  in_progress=""
}

write_manifest() {
  deps_table | while read -r name repository ref; do
    echo "${name} ${repository} ${ref} $(git -C "${prefix}/${name}" rev-parse HEAD)"
  done >"${prefix}/${MANIFEST}"
}

# Paths relative to the file itself: the prefix stays valid when the checkout moves.
write_cache_file() {
  {
    echo "# Written by ${WRITTEN_BY}; do not edit. One source directory per FetchContent"
    echo "# name: FetchContent_MakeAvailable() takes it and downloads nothing."
    deps_table | while read -r name _ _; do
      upper="$(echo "${name}" | tr '[:lower:]' '[:upper:]')"
      echo "set(FETCHCONTENT_SOURCE_DIR_${upper} \"\${CMAKE_CURRENT_LIST_DIR}/${name}\" CACHE PATH \"fetched by ${WRITTEN_BY}\")"
    done
  } >"${prefix}/${CACHE_FILE}"
}

prefix="${DEFAULT_PREFIX}"
list_only=false
while [ $# -gt 0 ]; do
  case "$1" in
    --prefix)
      [ $# -ge 2 ] || die "--prefix needs a directory"
      prefix="$2"
      shift 2
      ;;
    --prefix=*)
      prefix="${1#--prefix=}"
      shift
      ;;
    --list)
      list_only=true
      shift
      ;;
    -h | --help)
      usage
      exit 0
      ;;
    *)
      die "unknown argument '$1' (usage: fetch_deps.sh [--prefix DIR] [--list])"
      ;;
  esac
done

if "${list_only}"; then
  deps_table
  exit 0
fi

command -v git >/dev/null || die "git is not on PATH"
check_submodules

if [ ! -d "${prefix}" ]; then
  mkdir -p "${prefix}"
  created_prefix="${prefix}"
fi
prefix="$(cd "${prefix}" && pwd)"

# Not piped: fetch_one must run in this shell, so that a failure ends the run
# and cleanup sees what was in progress.
while read -r name repository ref; do
  fetch_one "${name}" "${repository}" "${ref}"
done <<EOF
$(deps_table)
EOF

write_manifest
write_cache_file

echo
echo "Fetched sources are in ${prefix} (${MANIFEST} lists the commits)."
if [ "${prefix}" = "${DEFAULT_PREFIX}" ]; then
  echo "CECE's CMakeLists.txt reads ${prefix}/${CACHE_FILE} by itself: no configure argument is needed."
else
  echo "Configure CECE with: -C ${prefix}/${CACHE_FILE}"
fi
