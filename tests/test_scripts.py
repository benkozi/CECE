import os
import subprocess
import sys

# Add scripts directory to path to test functions directly if needed
sys.path.insert(
    0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "scripts"))
)


def test_verify_hemco_data_logic(tmp_path):
    import verify_hemco_data

    # Test valid file
    test_file = tmp_path / "test.nc"
    test_file.write_text("dummy content")
    assert verify_hemco_data.verify_netcdf(str(test_file)) is True

    # Test missing file
    assert verify_hemco_data.verify_netcdf("non_existent.nc") is False

    # Test empty file
    empty_file = tmp_path / "empty.nc"
    empty_file.write_text("")
    assert verify_hemco_data.verify_netcdf(str(empty_file)) is False


def test_download_hemco_data_cli():
    # We don't want to actually download anything in CI unless we have to,
    # but we can test the CLI parsing and path construction.
    script = os.path.abspath(
        os.path.join(
            os.path.dirname(__file__), "..", "scripts", "download_hemco_data.py"
        )
    )

    # Test help message
    result = subprocess.run(
        [sys.executable, script, "--help"], capture_output=True, text=True, check=False
    )
    assert result.returncode == 0
    assert "Download HEMCO data" in result.stdout


def test_hemco_to_cece_cli_error():
    script = os.path.abspath(
        os.path.join(os.path.dirname(__file__), "..", "scripts", "hemco_to_cece.py")
    )

    # Test missing argument
    result = subprocess.run(
        [sys.executable, script], capture_output=True, text=True, check=False
    )
    assert result.returncode != 0
    assert "the following arguments are required" in result.stderr


def test_visualize_stack_cli(tmp_path):
    script = os.path.abspath(
        os.path.join(os.path.dirname(__file__), "..", "scripts", "visualize_stack.py")
    )

    # Create a dummy config
    config = tmp_path / "test_config.yaml"
    config.write_text(
        "species:\n  NO2:\n    - operation: add\n      hierarchy: 1\n      field: f1\n"
    )

    # Test CLI execution
    # Note: we might want to mock matplotlib to avoid GUI/window issues if it was a real environment,
    # but here it's likely headless. We'll just check if it runs without error.
    result = subprocess.run(
        [sys.executable, script, str(config)],
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode == 0
    assert "--- Stacking Plan for NO2 ---" in result.stdout
    assert "Saved stacking plan visualization" in result.stdout


# ── scripts/build-and-test-container.py ──────────────────────────────────────
# The module name is hyphenated, so it is loaded by path rather than imported.
# Nothing here runs docker: the build phase's bash command is a pure function
# and the docker invocation is captured by replacing subprocess.check_call.


def _load_build_script():
    import importlib.util
    from pathlib import Path

    path = (
        Path(__file__).resolve().parent.parent
        / "scripts"
        / "build-and-test-container.py"
    )
    spec = importlib.util.spec_from_file_location("build_and_test_container", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_build_command_default_builds_all_at_bounded_jobs():
    btc = _load_build_script()
    command = btc.build_command("/work", None, 8)
    configure, build = command.split(" && ")
    assert configure.startswith("[ -f /work/build/CMakeCache.txt ] || cmake -S /work")
    assert "-DCECE_MPIEXEC_CONTAINER_FLAGS=ON" in configure
    assert build == "cmake --build /work/build -j 8"
    assert "--target" not in command


def test_build_command_single_and_repeated_targets():
    btc = _load_build_script()
    single = btc.build_command("/work", ["cece_standalone_driver"], 4)
    assert single.endswith(
        "cmake --build /work/build -j 4 --target cece_standalone_driver"
    )
    double = btc.build_command("/work", ["a", "b"], 4)
    assert double.endswith("cmake --build /work/build -j 4 --target a --target b")


def test_parse_args_defaults(monkeypatch):
    btc = _load_build_script()
    monkeypatch.setattr(sys, "argv", ["build-and-test-container.py"])
    args = btc.parse_args()
    assert args.target is None
    assert args.jobs == (os.cpu_count() or 1)
    assert args.mount == "/work"
    assert args.image == "cece/cece-dev"
    assert not args.no_build and not args.no_test and not args.clean


def test_parse_args_target_repeatable_and_jobs(monkeypatch):
    btc = _load_build_script()
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "build-and-test-container.py",
            "--target",
            "a",
            "--target",
            "b",
            "--jobs",
            "4",
        ],
    )
    args = btc.parse_args()
    assert args.target == ["a", "b"]
    assert args.jobs == 4


def test_parse_args_rejects_non_positive_jobs(monkeypatch):
    import pytest

    btc = _load_build_script()
    for bad in ("0", "-1"):
        monkeypatch.setattr(sys, "argv", ["build-and-test-container.py", "--jobs", bad])
        with pytest.raises(SystemExit):
            btc.parse_args()


def test_build_passes_command_to_container(monkeypatch):
    btc = _load_build_script()
    calls = []
    monkeypatch.setattr(btc.subprocess, "check_call", calls.append)

    btc.build("img:tag", "/work", ["cece_standalone_driver"], 4)

    assert len(calls) == 1
    argv = calls[0]
    assert argv[:3] == ["docker", "run", "--rm"]
    assert f"{btc.REPO_ROOT}:/work" in argv
    assert argv[-4:-1] == ["img:tag", "/bin/bash", "-c"]
    assert argv[-1] == btc.build_command("/work", ["cece_standalone_driver"], 4)


def test_plot_utc_grid_polygons_tile_the_globe():
    import numpy as np
    import plot_utc_grid
    import pytest

    def area(poly):
        x, y = poly[:, 0], poly[:, 1]
        return 0.5 * abs(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1)))

    # A 1 deg run is the narrowest case (it once came out as a triangle).
    for west, east in [(0.0, 1.0), (0.0, 10.0), (-180.0, 180.0)]:
        poly = plot_utc_grid.densified_run(west, east, 0.0, 1.0)
        assert area(poly) == pytest.approx(east - west)

    # Two 90 deg rows: three equal-offset runs that must cover the whole 360x180 map.
    ncols = np.array([4, 4])
    cells = np.array([0, 0, 4, 4, 8, 8, 8, 8], dtype=np.int8)
    polygons, hours = plot_utc_grid.build_merged_polygons(ncols, cells)
    assert hours.tolist() == [0.0, 1.0, 2.0]
    assert sum(area(p) for p in polygons) == pytest.approx(360.0 * 180.0)


def test_local_weekday_checker_rejects_nan_and_masked_output(tmp_path):
    import numpy as np
    import pytest

    pytest.importorskip("netCDF4")
    import stream_local_weekday_helper as helper

    def check_with(name, values):
        out_dir = tmp_path / name
        out_dir.mkdir()
        with helper.Dataset(out_dir / "wk_20260112_210000.nc", "w") as ds:
            ds.createDimension("lat", helper.NY)
            ds.createDimension("lon", helper.NX)
            lat = ds.createVariable("lat", "f8", ("lat",))
            lon = ds.createVariable("lon", "f8", ("lon",))
            lat[:] = -90.0 + (np.arange(helper.NY) + 0.5) * 180.0 / helper.NY
            lon[:] = -180.0 + (np.arange(helper.NX) + 0.5) * 360.0 / helper.NX
            ds.createVariable("wk", "f8", ("lat", "lon"), fill_value=-999.0)[:] = values
        return helper.check(str(out_dir), "utc")

    shape = (helper.NY, helper.NX)
    assert check_with("good", np.full(shape, 1.0)) == 0
    assert check_with("nan", np.full(shape, np.nan)) == 1
    assert check_with("masked", np.ma.masked_all(shape)) == 1


# --- scripts/fetch_deps.sh -------------------------------------------------------------------------------
# The script is run for real, offline: git's url.<base>.insteadOf (given through the environment) points the
# three GitHub URLs at stand-in repositories, so no test reaches the network and the script has no test hook.

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
FETCH_DEPS = os.path.join(REPO_ROOT, "scripts", "fetch_deps.sh")
# FetchContent name -> (repository, ref): the script's table.
FETCH_DEPS_TABLE = {
    "kokkos": ("https://github.com/kokkos/kokkos.git", "5.1.1"),
    "kokkos-kernels": ("https://github.com/kokkos/kokkos-kernels.git", "5.1.1"),
    "ArborX": ("https://github.com/arborx/ArborX.git", "v2.1"),
}
_GIT_ID = ["-c", "user.name=test", "-c", "user.email=test@example.invalid"]


def _git(*args, cwd=None):
    return subprocess.run(
        ["git", *args], cwd=cwd, capture_output=True, text=True, check=True
    ).stdout.strip()


def _fetch_deps_env(base):
    """An environment in which https://github.com/ is the directory `base`."""
    env = dict(os.environ)
    env["GIT_CONFIG_COUNT"] = "1"
    env["GIT_CONFIG_KEY_0"] = f"url.file://{base}/.insteadOf"
    env["GIT_CONFIG_VALUE_0"] = "https://github.com/"
    return env


def _fetch_deps_fixture(tmp_path, submodules=True):
    """A stand-in checkout holding a copy of the script (and the two submodule files it checks), and one
    stand-in origin per row of the table with the row's ref as a tag (annotated for kokkos, as upstream's
    are) one commit behind the branch tip. Returns the script, the checkout, the environment and the
    tagged commit of each name."""
    import shutil

    root = tmp_path / "CECE"
    (root / "scripts").mkdir(parents=True)
    script = root / "scripts" / "fetch_deps.sh"
    shutil.copy(FETCH_DEPS, script)
    if submodules:
        for path in (
            "extern/yaml-cpp/CMakeLists.txt",
            "extern/helm/libs/axis/CMakeLists.txt",
        ):
            (root / path).parent.mkdir(parents=True)
            (root / path).write_text("# stand-in\n")

    base = tmp_path / "github"
    commits = {}
    for name, (url, ref) in FETCH_DEPS_TABLE.items():
        origin = base / url.removeprefix("https://github.com/")
        origin.mkdir(parents=True)
        _git("init", "-q", cwd=origin)
        (origin / "CMakeLists.txt").write_text(f"# {name} {ref}\n")
        _git("add", "-A", cwd=origin)
        _git(*_GIT_ID, "commit", "-q", "-m", f"{name} {ref}", cwd=origin)
        annotate = ["-a", "-m", ref] if name == "kokkos" else []
        _git(*_GIT_ID, "tag", *annotate, ref, cwd=origin)
        commits[name] = _git("rev-parse", "HEAD", cwd=origin)
        (origin / "later.txt").write_text("after the tag\n")
        _git("add", "-A", cwd=origin)
        _git(*_GIT_ID, "commit", "-q", "-m", "after the tag", cwd=origin)
    return script, root, _fetch_deps_env(base), commits


def _run_fetch_deps(script, env, *args):
    return subprocess.run(
        ["bash", str(script), *args],
        capture_output=True,
        text=True,
        check=False,
        env=env,
    )


def test_fetch_deps_list_prints_the_table_and_fetches_nothing(tmp_path):
    prefix = tmp_path / "prefix"
    result = _run_fetch_deps(
        FETCH_DEPS, dict(os.environ), "--list", "--prefix", str(prefix)
    )
    assert result.returncode == 0, result.stderr
    rows = [line.split() for line in result.stdout.splitlines()]
    assert rows == [[name, url, ref] for name, (url, ref) in FETCH_DEPS_TABLE.items()]
    assert not prefix.exists()


def test_fetch_deps_table_matches_the_cmake_pins():
    import re

    declared = {}
    for path in ("CMakeLists.txt", "extern/helm/libs/axis/CMakeLists.txt"):
        with open(os.path.join(REPO_ROOT, path)) as handle:
            text = handle.read()
        for name, url, tag in re.findall(
            r"FetchContent_Declare\(\s*(\S+)\s+GIT_REPOSITORY\s+(\S+)\s+GIT_TAG\s+([^\s)]+)",
            text,
        ):
            declared.setdefault(name, set()).add((url, tag))
    # A pin that moves in CMake fails here until the script's table follows.
    for name, row in FETCH_DEPS_TABLE.items():
        assert declared[name] == {row}, name


def test_fetch_deps_fetches_each_row_at_its_ref(tmp_path):
    script, root, env, commits = _fetch_deps_fixture(tmp_path)
    result = _run_fetch_deps(script, env)
    assert result.returncode == 0, result.stderr

    deps = root / "deps"  # the default prefix: <repository>/deps
    for name, commit in commits.items():
        assert _git("rev-parse", "HEAD", cwd=deps / name) == commit
        assert _git("rev-parse", "--is-shallow-repository", cwd=deps / name) == "true"
        assert not (deps / name / "later.txt").exists()
    assert (deps / "manifest.txt").read_text().splitlines() == [
        f"{name} {url} {ref} {commits[name]}"
        for name, (url, ref) in FETCH_DEPS_TABLE.items()
    ]
    # Paths relative to the file itself, so the directory can move with the checkout.
    note = '"fetched by CECE scripts/fetch_deps.sh"'
    assert [
        line
        for line in (deps / "cece-deps.cmake").read_text().splitlines()
        if not line.startswith("#")
    ] == [
        f'set(FETCHCONTENT_SOURCE_DIR_KOKKOS "${{CMAKE_CURRENT_LIST_DIR}}/kokkos" CACHE PATH {note})',
        f'set(FETCHCONTENT_SOURCE_DIR_KOKKOS-KERNELS "${{CMAKE_CURRENT_LIST_DIR}}/kokkos-kernels" CACHE PATH {note})',
        f'set(FETCHCONTENT_SOURCE_DIR_ARBORX "${{CMAKE_CURRENT_LIST_DIR}}/ArborX" CACHE PATH {note})',
    ]
    # With the default prefix CECE's own CMakeLists.txt reads the file: no argument to pass.
    assert "-C " not in result.stdout
    assert "no configure argument" in result.stdout


def test_fetch_deps_second_run_needs_no_network(tmp_path):
    script, root, env, _ = _fetch_deps_fixture(tmp_path)
    assert _run_fetch_deps(script, env).returncode == 0
    manifest = (root / "deps" / "manifest.txt").read_text()

    offline = _fetch_deps_env(tmp_path / "unreachable")
    result = _run_fetch_deps(script, offline)
    assert result.returncode == 0, result.stderr
    assert (root / "deps" / "manifest.txt").read_text() == manifest


def test_fetch_deps_prefix_prints_the_configure_argument(tmp_path):
    script, root, env, commits = _fetch_deps_fixture(tmp_path)
    prefix = tmp_path / "elsewhere"
    result = _run_fetch_deps(script, env, "--prefix", str(prefix))
    assert result.returncode == 0, result.stderr
    assert _git("rev-parse", "HEAD", cwd=prefix / "ArborX") == commits["ArborX"]
    assert f"-C {prefix.resolve()}/cece-deps.cmake" in result.stdout
    assert not (root / "deps").exists()


def test_fetch_deps_directory_at_another_ref_fails_and_is_kept(tmp_path):
    script, root, env, commits = _fetch_deps_fixture(tmp_path)
    assert _run_fetch_deps(script, env).returncode == 0
    kokkos = root / "deps" / "kokkos"
    _git(
        "config", "fetch-deps.ref", "5.0.0", cwd=kokkos
    )  # as if the table's pin had moved since

    result = _run_fetch_deps(script, env)
    assert result.returncode != 0
    assert (
        str(kokkos) in result.stderr
        and "5.0.0" in result.stderr
        and "5.1.1" in result.stderr
    )
    assert _git("rev-parse", "HEAD", cwd=kokkos) == commits["kokkos"]


def test_fetch_deps_leaves_a_foreign_directory_alone(tmp_path):
    script, root, env, _ = _fetch_deps_fixture(tmp_path)
    foreign = root / "deps" / "ArborX"
    foreign.mkdir(parents=True)
    (foreign / "mine.txt").write_text("not the script's\n")

    result = _run_fetch_deps(script, env)
    assert result.returncode != 0
    assert str(foreign) in result.stderr
    assert (foreign / "mine.txt").exists()
    assert not (root / "deps" / "cece-deps.cmake").exists()


def test_fetch_deps_failed_fetch_removes_what_it_created(tmp_path):
    script, root, _, _ = _fetch_deps_fixture(tmp_path)
    result = _run_fetch_deps(script, _fetch_deps_env(tmp_path / "unreachable"))
    assert result.returncode != 0
    assert not (root / "deps" / "kokkos").exists()
    assert not (root / "deps" / "cece-deps.cmake").exists()


def test_fetch_deps_missing_submodule_fails_with_the_command(tmp_path):
    script, root, env, _ = _fetch_deps_fixture(tmp_path, submodules=False)
    result = _run_fetch_deps(script, env)
    assert result.returncode != 0
    assert "git submodule update --init --recursive" in result.stderr
    assert not (root / "deps").exists()


def test_cmake_reads_the_fetched_sources_before_the_first_lookup():
    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        text = handle.read()
    # From the model's own directory (CECE may be a subdirectory of a host model), before Kokkos is looked for.
    include = text.index('"${CMAKE_CURRENT_SOURCE_DIR}/deps/cece-deps.cmake"')
    assert include < text.index("find_package(Kokkos")
    assert 'cece_register_dep("fetched sources"' in text
    # The default prefix is never committed.
    ignored = subprocess.run(
        ["git", "check-ignore", "-q", "deps/manifest.txt"], cwd=REPO_ROOT, check=False
    )
    assert ignored.returncode == 0


# --- cmake/CeceKokkosKernelsOptions.cmake ----------------------------------------------------------------
# Kokkos Kernels 5.1.1, built from source without its default instantiations (what HELM AXIS asks for),
# force-caches KOKKOSKERNELS_ENABLE_SUPERNODAL_SPTRSV, a spelling its own option check refuses on the next
# configure of the same build directory. CECE turns the feature off before HELM is added.

KOKKOS_KERNELS_SOURCE = os.path.join(REPO_ROOT, "deps", "kokkos-kernels")
RECONFIGURE_PROJECT = os.path.join(REPO_ROOT, "tests", "kokkos_kernels_reconfigure")


def test_cmake_sets_the_kokkos_kernels_options_before_helm():
    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        text = handle.read()
    include = text.index(
        'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CeceKokkosKernelsOptions.cmake")'
    )
    assert include < text.index("add_subdirectory(extern/helm/libs/axis")


def _configure_kokkos_kernels_options(build, cece_options):
    return subprocess.run(
        [
            "cmake",
            "-S",
            RECONFIGURE_PROJECT,
            "-B",
            str(build),
            f"-DCECE_TEST_KK_SOURCE={KOKKOS_KERNELS_SOURCE}",
            f"-DCECE_TEST_CECE_OPTIONS={'ON' if cece_options else 'OFF'}",
        ],
        capture_output=True,
        text=True,
        check=False,
    )


def test_a_build_directory_with_kokkos_kernels_configures_twice(tmp_path):
    import shutil

    import pytest

    if not os.path.isdir(KOKKOS_KERNELS_SOURCE) or shutil.which("cmake") is None:
        pytest.skip("needs cmake and deps/kokkos-kernels (run scripts/fetch_deps.sh)")
    refused = "You provided KOKKOSKERNELS_ENABLE_SUPERNODAL_SPTRSV"

    # With CECE's options, any number of configures.
    fixed = tmp_path / "fixed"
    for _ in range(3):
        done = _configure_kokkos_kernels_options(fixed, cece_options=True)
        assert done.returncode == 0, done.stderr
        assert "Disabling SUPERNODAL_SPTRSV" not in done.stderr

    # Without them, the second fails. If this stops failing, Kokkos Kernels has fixed it and the options
    # file can go.
    plain = tmp_path / "plain"
    assert _configure_kokkos_kernels_options(plain, cece_options=False).returncode == 0
    done = _configure_kokkos_kernels_options(plain, cece_options=False)
    assert done.returncode != 0
    assert refused in done.stderr

    # A build directory left that way by an earlier CECE is repaired, not just avoided.
    done = _configure_kokkos_kernels_options(plain, cece_options=True)
    assert done.returncode == 0, done.stderr
    done = _configure_kokkos_kernels_options(plain, cece_options=True)
    assert done.returncode == 0, done.stderr


# --- cmake/CeceFortranFlags.cmake ------------------------------------------------------------------------
# GNU Fortran ends a free-form line at 132 columns, counted after the preprocessor has run, and __FILE__
# becomes the absolute path of the source. The NUOPC cap passes file=__FILE__ to ESMF's error checks, so
# without -ffree-line-length-none it compiles in a checkout with a short path and not in one with a long one.

FORTRAN_FLAGS_FILE = os.path.join(REPO_ROOT, "cmake", "CeceFortranFlags.cmake")
LINE_LENGTH_PROJECT = os.path.join(REPO_ROOT, "tests", "gnu_fortran_line_length")


def test_cmake_sets_the_fortran_flags_before_any_fortran_target():
    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        text = handle.read()
    include = text.index(
        'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CeceFortranFlags.cmake")'
    )
    # After the language is enabled (the file reads the compiler's id), before the first target.
    assert text.index("enable_language(Fortran)") < include
    assert include < text.index("add_subdirectory(")
    with open(FORTRAN_FLAGS_FILE) as handle:
        flags = handle.read()
    assert 'CMAKE_Fortran_COMPILER_ID STREQUAL "GNU"' in flags
    assert "-ffree-line-length-none" in flags


def _build_line_length_project(source, build, flags_file):
    configure = subprocess.run(
        [
            "cmake",
            "-S",
            str(source),
            "-B",
            str(build),
            "-DCMAKE_Fortran_COMPILER=gfortran",
            f"-DCECE_TEST_FLAGS_FILE={flags_file}",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    assert configure.returncode == 0, configure.stderr
    return subprocess.run(
        ["cmake", "--build", str(build)], capture_output=True, text=True, check=False
    )


def test_gnu_fortran_compiles_a_source_whose_path_is_long(tmp_path):
    import shutil

    import pytest

    if shutil.which("gfortran") is None or shutil.which("cmake") is None:
        pytest.skip("needs cmake and gfortran")
    # A checkout far from the root of the filesystem: the path alone is longer than a line may be.
    source = tmp_path / ("a" * 70) / ("b" * 70) / "project"
    shutil.copytree(LINE_LENGTH_PROJECT, source)
    assert len(str(source / "file_macro.F90")) > 132

    built = _build_line_length_project(source, tmp_path / "with", FORTRAN_FLAGS_FILE)
    assert built.returncode == 0, built.stdout + built.stderr

    # Without the flags the same source does not compile. If this stops failing, GNU Fortran no longer
    # needs the flag.
    built = _build_line_length_project(source, tmp_path / "without", "")
    assert built.returncode != 0
    assert "Line truncated" in built.stdout + built.stderr


LIBRARY_TYPE_FILE = os.path.join(REPO_ROOT, "cmake", "CeceLibraryType.cmake")
LIBRARY_TYPE_PROJECT = os.path.join(REPO_ROOT, "tests", "library_type")


def test_cmake_builds_its_libraries_as_the_library_type_file_decides():
    import re

    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        text = handle.read()
    include = text.index(
        'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CeceLibraryType.cmake")'
    )
    # Decided before either library is declared, and neither names a kind of its own.
    assert include < text.index("add_library(cece_core")
    for library in ("cece_core", "cece_driver"):
        declared = re.search(rf"add_library\(\s*{library}\s+(\S+)", text)
        assert declared is not None, library
        assert declared.group(1) == "${CECE_LIBRARY_KIND}", library


def test_cmake_gives_helm_logs_and_amio_the_kind_of_its_own_libraries():
    import re

    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        text = handle.read()
    include = text.index(
        'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CeceLibraryType.cmake")'
    )
    # HELM declares logs and amio with the kind its own options name, so the options have to be in
    # the cache, with CECE's kind, before either directory is added.
    for option, directory in (
        ("LOGS_LIBRARY_TYPE", "extern/helm/libs/logs"),
        ("AMIO_LIBRARY_TYPE", "extern/helm/libs/amio"),
    ):
        chosen = re.search(
            rf'set\(\s*{option}\s+"\$\{{CECE_LIBRARY_KIND\}}"\s+CACHE STRING\s+"[^"]*"\s+FORCE\s*\)',
            text,
        )
        assert chosen is not None, option
        assert (
            include < chosen.start() < text.index(f"add_subdirectory({directory} ")
        ), option


def test_cmake_leaves_the_standalone_driver_out_of_a_component_build():
    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        lines = handle.read().splitlines()
    driver = lines.index("  add_executable(cece_standalone_driver src/main.cpp)")
    # The tests run the driver, so a build with the tests has it whatever CECE is part of.
    assert lines[driver - 1] == "if(CECE_TOP_LEVEL OR CECE_BUILD_TESTING)"


def _decide_library_type(build, source, *arguments):
    return subprocess.run(
        [
            "cmake",
            "-S",
            str(source),
            "-B",
            str(build),
            f"-DCECE_TEST_LIBRARY_TYPE_FILE={LIBRARY_TYPE_FILE}",
            *arguments,
        ],
        capture_output=True,
        text=True,
        check=False,
    )


def _library_type_cases():
    alone = os.path.join(LIBRARY_TYPE_PROJECT, "component")
    host = LIBRARY_TYPE_PROJECT
    return [
        # CECE alone: shared, as it has always been, whatever BUILD_SHARED_LIBS says.
        ("alone", alone, [], "kind=SHARED top_level=ON"),
        (
            "alone-host-static",
            alone,
            ["-DBUILD_SHARED_LIBS=OFF"],
            "kind=SHARED top_level=ON",
        ),
        (
            "alone-asked-static",
            alone,
            ["-DCECE_LIBRARY_TYPE=STATIC"],
            "kind=STATIC top_level=ON",
        ),
        # A component of a host: what the host builds, static unless it says otherwise.
        ("component", host, [], "kind=STATIC top_level=OFF"),
        (
            "component-host-static",
            host,
            ["-DBUILD_SHARED_LIBS=OFF"],
            "kind=STATIC top_level=OFF",
        ),
        (
            "component-host-shared",
            host,
            ["-DBUILD_SHARED_LIBS=ON"],
            "kind=SHARED top_level=OFF",
        ),
        (
            "component-asked-shared",
            host,
            ["-DCECE_LIBRARY_TYPE=SHARED"],
            "kind=SHARED top_level=OFF",
        ),
    ]


def test_library_type_follows_the_host_when_cece_is_a_component(tmp_path):
    import shutil

    import pytest

    if shutil.which("cmake") is None:
        pytest.skip("needs cmake")
    for name, source, arguments, expected in _library_type_cases():
        done = _decide_library_type(tmp_path / name, source, *arguments)
        assert done.returncode == 0, f"{name}: {done.stderr}"
        assert f"decided: {expected}" in done.stdout, f"{name}: {done.stdout}"
        # The configure log says what was decided and why.
        assert "-- CECE libraries: " in done.stdout, f"{name}: {done.stdout}"


def test_library_type_rejects_a_kind_that_is_not_shared_or_static(tmp_path):
    import shutil

    import pytest

    if shutil.which("cmake") is None:
        pytest.skip("needs cmake")
    done = _decide_library_type(
        tmp_path / "build", LIBRARY_TYPE_PROJECT, "-DCECE_LIBRARY_TYPE=MODULE"
    )
    assert done.returncode != 0
    assert "CECE_LIBRARY_TYPE is 'MODULE'" in done.stderr
    assert "AUTO, SHARED or STATIC" in done.stderr


YAML_CPP_NAMESPACE_FILE = os.path.join(REPO_ROOT, "cmake", "CeceYamlCppNamespace.cmake")
YAML_CPP_NAMESPACE_PROJECT = os.path.join(REPO_ROOT, "tests", "yaml_cpp_namespace")


def test_cmake_gives_the_yaml_cpp_it_builds_a_namespace_of_its_own():
    with open(os.path.join(REPO_ROOT, "CMakeLists.txt")) as handle:
        text = handle.read()
    include = text.index(
        'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CeceYamlCppNamespace.cmake")'
    )
    made = text.index("FetchContent_MakeAvailable(yaml-cpp)")
    isolated = text.index("cece_isolate_yaml_cpp(yaml-cpp)")
    # Only the yaml-cpp CECE builds: an installed one is someone else's library.
    system = text.index('cece_register_dep("yaml-cpp" "system')
    assert include < system < made < isolated
    assert text.count("cece_isolate_yaml_cpp(") == 1
    # Before anything that compiles against the target is declared.
    assert isolated < text.index("add_subdirectory(extern/helm/libs/conf")


def _build_yaml_cpp_namespace_project(build, *arguments):
    configure = subprocess.run(
        [
            "cmake",
            "-S",
            YAML_CPP_NAMESPACE_PROJECT,
            "-B",
            str(build),
            f"-DCECE_TEST_NAMESPACE_FILE={YAML_CPP_NAMESPACE_FILE}",
            *arguments,
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    assert configure.returncode == 0, configure.stderr
    built = subprocess.run(
        ["cmake", "--build", str(build)], capture_output=True, text=True, check=False
    )
    return configure, built


def test_two_copies_of_yaml_cpp_link_into_one_program_and_each_caller_gets_its_own(
    tmp_path,
):
    import shutil

    import pytest

    if shutil.which("cmake") is None or shutil.which("c++") is None:
        pytest.skip("needs cmake and a C++ compiler")
    # Both copies in YAML: the link of the program stops on the second definition.
    _, clash = _build_yaml_cpp_namespace_project(
        tmp_path / "same", "-DCECE_YAML_CPP_NAMESPACE="
    )
    assert clash.returncode != 0
    assert (
        "multiple definition" in clash.stdout + clash.stderr
        or "duplicate symbol" in clash.stdout + clash.stderr
    )
    # CECE's copy in its own namespace: it links, and neither caller reaches the other's copy.
    configure, built = _build_yaml_cpp_namespace_project(tmp_path / "apart")
    assert "-- CECE yaml-cpp namespace: cece_yaml" in configure.stdout
    assert built.returncode == 0, built.stdout + built.stderr
    ran = subprocess.run(
        [str(tmp_path / "apart" / "consumer")],
        capture_output=True,
        text=True,
        check=False,
    )
    assert ran.stdout == "cece 8 esmf 6\n"


def test_yaml_cpp_namespace_must_be_an_identifier(tmp_path):
    import shutil

    import pytest

    if shutil.which("cmake") is None or shutil.which("c++") is None:
        pytest.skip("needs cmake and a C++ compiler")
    done = subprocess.run(
        [
            "cmake",
            "-S",
            YAML_CPP_NAMESPACE_PROJECT,
            "-B",
            str(tmp_path / "build"),
            f"-DCECE_TEST_NAMESPACE_FILE={YAML_CPP_NAMESPACE_FILE}",
            "-DCECE_YAML_CPP_NAMESPACE=not-a-name",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    assert done.returncode != 0
    assert "CECE_YAML_CPP_NAMESPACE is 'not-a-name'" in done.stderr
