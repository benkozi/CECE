# User's Guide

This guide covers the prerequisites, build process, configuration, and execution of the CECE component.

## Prerequisites

To build CECE, you need the following dependencies:

- **C++20 Compiler** (GCC 10+, Clang 12+)
- **CMake** (3.20+)
- **Kokkos** (4.0+)
- **ESMF** (8.0+)
- **MPI** (OpenMPI, MPICH, etc.)
- **HELM CONF** (included)
- **AMIO** (Asynchronous Multidimensional I/O, via HELM)
- **NetCDF** (C and Fortran interfaces)
- **Python 3.10+** (for scripts and testing)

### Docker Environment (Recommended)

The easiest way to get started is using the JCSDA development container, which comes with all dependencies pre-installed.

1.  **Run the Setup Script**:
    ```bash
    ./setup.sh
    ```
2.  **Activate the Environment**:
    Inside the container, ensure the Spack environment is active:
    ```bash
    source /opt/spack-environment/activate.sh
    ```

#### Troubleshooting Docker Issues
If you encounter `overlayfs` errors or other Docker-related environment issues when running the setup script, you can use the provided fix utility:
```bash
./scripts/fix_docker_and_setup.sh
```

## Building CECE

### Standard Build in JCSDA Docker

```bash
# Inside the JCSDA Docker container
source /opt/spack-environment/activate.sh
mkdir build && cd build
cmake ..
make -j$(nproc)
```

This relies on CECE's default `CMAKE_BUILD_TYPE` (`RelWithDebInfo`: optimized, with debug symbols).
For a leaner production build without debug symbols, pass `-DCMAKE_BUILD_TYPE=Release` explicitly.
For active development, `-DCMAKE_BUILD_TYPE=Debug` disables optimizations so tools like `gdb` and sanitizers behave predictably, at the cost of much slower runtime.

### Build Options

| Option | Description | Default |
| --- | --- | --- |
| `CMAKE_BUILD_TYPE` | Build type (RelWithDebInfo, Release, Debug) | `RelWithDebInfo` |
| `Kokkos_ENABLE_SERIAL` | Enable Serial execution space | `ON` |
| `Kokkos_ENABLE_OPENMP` | Enable OpenMP multi-core support | `ON` (if OpenMP detected) |
| `Kokkos_ENABLE_CUDA` | Enable NVIDIA GPU support | `OFF` |
| `Kokkos_ENABLE_HIP` | Enable AMD GPU support | `OFF` |
| `CECE_LIBRARY_TYPE` | Kind of `cece_core` and `cece_driver`: `AUTO`, `SHARED` or `STATIC` (see [Building CECE Inside a Host Model](#building-cece-inside-a-host-model)) | `AUTO` |
| `CECE_YAML_CPP_NAMESPACE` | Namespace of the yaml-cpp CECE builds itself, in place of `YAML`; empty leaves it as `YAML` (see [Building CECE Inside a Host Model](#building-cece-inside-a-host-model)) | `cece_yaml` |

Example for targeting NVIDIA GPUs:
```bash
cmake .. -DKokkos_ENABLE_CUDA=ON -DKokkos_ARCH_AMPERE80=ON
```

Example for CPU-only with OpenMP (same as defaults, assuming OpenMP support is detected at configure time, but explicit):
```bash
cmake .. -DKokkos_ENABLE_SERIAL=ON -DKokkos_ENABLE_OPENMP=ON
```

### Building Without a Network (HPC Compute Nodes)

CECE looks for Kokkos, Kokkos Kernels and ArborX with `find_package()` and, when one is missing, downloads it at configure time (`FetchContent`). On a machine whose software stack lacks them and whose builds run where there is no network (a compute node), that download fails. `scripts/fetch_deps.sh` fetches the three as sources beforehand:

```bash
# On a node with the network (a login node), once per checkout
git submodule update --init --recursive
./scripts/fetch_deps.sh

# Anywhere, offline: no extra argument
cmake -S . -B build -DENABLE_ESMF=ON -DCECE_BUILD_TESTING=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j8
```

| Source | Ref | Directory |
| --- | --- | --- |
| Kokkos | `5.1.1` | `deps/kokkos` |
| Kokkos Kernels | `5.1.1` | `deps/kokkos-kernels` |
| ArborX | `v2.1` | `deps/ArborX` |

- The script writes shallow checkouts into `deps/` in the CECE checkout (gitignored), with `deps/manifest.txt` (the commit of each) and `deps/cece-deps.cmake`. That file holds one `FETCHCONTENT_SOURCE_DIR_<NAME>` cache entry per source, so `FetchContent` takes the directory and downloads nothing.
- CECE's `CMakeLists.txt` reads `deps/cece-deps.cmake` by itself when the file exists, and the configure then prints `CECE dependency fetched sources: <directory>`. This also holds when CECE is a subdirectory of a host model: run the script in the CECE checkout before the host's compile job, and pass nothing.
- For any other place use `./scripts/fetch_deps.sh --prefix DIR` and configure with `-C DIR/cece-deps.cmake`. An entry given that way, or with `-D`, takes precedence over `deps/`.
- A package the stack does provide is still preferred: the fetched sources are only what the `FetchContent` fallbacks use. For that reason `CECE_FETCH_DEPS` (on by default) has to stay on; it switches those fallbacks, not this script.
- `FETCHCONTENT_FULLY_DISCONNECTED=ON` is the caller's to set. It makes a missing source stop the configure at once and keeps CMake from trying the network.
- The script does not fetch what only the test suite needs (GTest, RapidCheck, the grid files, the Python test environment). A configure with `CECE_BUILD_TESTING=ON` still needs the network: configure with it off where there is none, then configure the same build directory again with `-DCECE_BUILD_TESTING=ON -DFETCHCONTENT_FULLY_DISCONNECTED=OFF` on a node that has it.
- A second run leaves a directory that is already at its ref alone and needs no network. When a ref in the script's table has moved, the script stops and names the directory: remove it and run again. To stop using fetched sources, delete `deps/`.

### Building CECE Inside a Host Model

A host model that builds its components in one CMake tree adds CECE with `add_subdirectory()`, as the UFS weather model does. CECE then builds what the host builds:

| CECE is | `cece_core`, `cece_driver` | `cece_standalone_driver` |
| --- | --- | --- |
| the project being built | shared libraries | built |
| a component of a host | static libraries, or shared when the host sets `BUILD_SHARED_LIBS=ON` | left out, unless `CECE_BUILD_TESTING=ON` (the tests run it) |

The configure log says which, and why: `CECE libraries: STATIC (a component of <host>, which builds static libraries)`.

- A host that links static components into one executable with its Fortran driver needs the static kind. Such a host usually finds ESMF as a static library with ESMF's own `FindESMF.cmake`, which puts `esmf.mk`'s Fortran link line on the `ESMF::ESMF` target. A shared `cece_core` is linked by the C++ driver, which rejects the Fortran driver's options on that line (with the Intel compilers `icpx: error: unknown argument: '-cxxlib'` and `'-threads'`). A static `cece_core` has no link step: that line is used once, by the host, with the driver it is for.
- The host sets `ENABLE_ESMF=ON` and `CECE_BUILD_TESTING=OFF` before the `add_subdirectory()` call and links `cece_nuopc_cap`. The test executables are C++ links against the same ESMF target, so a host with a static ESMF and the Intel compilers cannot build them in its tree: run CECE's tests from a build of CECE by itself.
- `-DCECE_LIBRARY_TYPE=SHARED` or `STATIC` overrides the choice either way, for a host that wants shared CECE libraries beside its own static ones, or for a static build of CECE by itself.
- The two HELM libraries with a kind of their own, `logs` and `amio_core`, take the kind of `cece_core`: CECE sets HELM's `LOGS_LIBRARY_TYPE` and `AMIO_LIBRARY_TYPE` from it, and the configure log says `CECE HELM libraries (logs, amio): STATIC`. A static host therefore gets an executable that needs no `liblogs.so` or `libamio.so` at run time, which matters where the host copies the executable out of the build tree and removes the tree (the UFS weather model's `tests/compile.sh` does). A value given for either HELM option on the command line is overwritten: choose the kind with `CECE_LIBRARY_TYPE`.
- The yaml-cpp CECE builds itself (from `extern/yaml-cpp`, when the software stack has none) is compiled into the namespace `cece_yaml`, and the configure log says so: `CECE yaml-cpp namespace: cece_yaml`. ESMF carries a yaml-cpp of its own in the namespace `YAML`, and a static `libesmf.a` holds its objects; without a name of its own, CECE's copy collides with it in the host's executable (`multiple definition of 'YAML::Tag::Tag(YAML::Token const&)'`), or the link passes and a call lands in the wrong copy. The name is a compile definition (`YAML=cece_yaml`) on the `yaml-cpp` target, so it reaches every target that links it: another component of the same tree that links that target gets the same name and needs no change. Sources keep writing `YAML::`. A yaml-cpp installed in the stack is left as it is. `-DCECE_YAML_CPP_NAMESPACE=<name>` picks another name; an empty value leaves `YAML`.

## YAML Configuration

CECE is configured using a YAML file that defines emission species, data sources, scaling factors, and processing parameters. The configuration system is built around the powerful **Stacking Engine** that combines multiple emission layers with sophisticated hierarchy and scaling rules.

For complete configuration reference with all available options, see the [Configuration Documentation](configuration.md).

For technical details about how the Stacking Engine processes these configurations, see the [Stacking Engine Documentation](stacking_engine.md).

### Basic Configuration Structure

```yaml
# Driver timing configuration
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-01T06:00:00"
  timestep_seconds: 3600

# Computational grid specification
  grid:
    nx: 144
    ny: 91
    lon_min: -180.0
    lon_max: 177.5
    lat_min: -90.0
    lat_max: 90.0

# Species with hierarchical emission layers
species:
  co:
    - field: "global_co_inventory"
      operation: "add"
      scale: 1.0
      category: "anthropogenic"
      hierarchy: 1

  nox:
    - field: "surface_nox"
      operation: "add"
      category: "anthropogenic"
      hierarchy: 1
      vdist:
        method: pbl               # Distribute in boundary layer

    - field: "aircraft_nox"
      operation: "add"
      category: "transportation"
      hierarchy: 1
      vdist:
        method: height            # Distribute by altitude
        h_start: 9000.0           # 9-12 km cruise altitude
        h_end: 12000.0

# Physics schemes for process-based emissions
physics_schemes:
  - name: "sea_salt_geos12"
    language: "cpp"
    options:
      mechanism_file: data/speciation/spc_gocart.yaml
      speciation_file: data/speciation/map_gocart.yaml
      speciation_dataset: SEASALT

# Data streams for external inventories
cece_data:
  streams:
    - name: "GLOBAL_INVENTORY"
      file: "/data/inventories/global_emissions.nc"
      taxmode: "cycle"
      variables:
        - file: "CO_total"
          model: "global_co_inventory"

# Diagnostic and output configuration
diagnostics:
  output_interval: 3600
  variables: ["co", "nox"]

output:
  enabled: true
  directory: "./output"
  filename_pattern: "cece_{YYYY}{MM}{DD}_{HH}.nc"
  frequency_steps: 1
  fields: ["co", "nox"]
```

### Key Configuration Concepts

- **Hierarchical Processing**: Layers within categories are processed by hierarchy (higher numbers take precedence)
- **Operations**: `add` (accumulate), `replace` (override with mask)
- **Vertical Distribution**: Multiple algorithms for mapping 2D emissions to 3D grids
- **Temporal Scaling**: Diurnal, weekly, and seasonal variation profiles
- **Environmental Dependencies**: Dynamic scaling based on meteorological fields
- **Data Stream Integration**: External data ingestion with AMIO and AXIS regridding

For complete configuration reference with all available options, see the [Configuration Documentation](configuration.md).

## Data Streams Configuration

Data streams are configured inline in the `cece_data` section of the main YAML config file:

```yaml
cece_data:
  streams:
    - name: "anthro_emissions"
      file: "/data/emissions/CEDS_CO_anthro_2020.nc"
      # cadence defaults to "series": the file's own time axis is decoded and the
      # simulation time is bracketed against the actual record times.
      taxmode: "cycle"
      tintalgo: "linear"
      mapalgo: "consd"
      variables:
        - file: "CO_emis"
          model: "CEDS_CO"

    - name: "biogenic_emissions"
      file: "/data/emissions/MEGAN_ISOP_2020.nc"
      taxmode: "cycle"
      tintalgo: "linear"
      mapalgo: "consd"
      variables:
        - file: "ISOP_emis"
          model: "MEGAN_ISOP"

    - name: "diurnal_profile"
      file: "/data/profiles/diurnal_factors.nc"
      cadence: "hourly"   # 24-record hour-of-day climatology, not a time series
      mapalgo: "bilinear"
      variables:
        - file: "FH_weekday"
          model: "DIURNAL_SCALE"
```

By default (`cadence: series`) CECE decodes the file's CF time axis and selects the
record(s) matching the simulation date-time. Use `cadence: hourly`/`weekly` for
climatological profiles indexed by hour-of-day or day-of-week, and `cadence: stepwise`
to ignore time and walk the record index one step at a time.

For the full set of stream options (cadence, data_model, refresh_interval_seconds, etc.), see the [Configuration Documentation](configuration.md#cece_data).

## Running CECE

### Standalone NUOPC Driver

The standalone NUOPC driver (`cece_nuopc_driver`) demonstrates the standard NUOPC lifecycle and how to manage CECE as a child model.

1.  **Configure**: Edit `cece_config.yaml` to specify your species, layers, and simulation parameters.
    The driver can be controlled via a `driver` block in `cece_config.yaml`:
    ```yaml
    driver:
      start_time: "2024-01-01T00:00:00"
      end_time: "2024-01-02T00:00:00"
      timestep_seconds: 3600
      grid:
        nx: 72
        ny: 46
        nz: 1
    ```

2.  **Build**: The driver is built as part of the main project.

3.  **Run**:
    ```bash
    cd build
    ./bin/cece_nuopc_driver
    ```

### Basic Example Driver

CECE also provides a simpler `example_driver` for basic C++ integration tests.

1.  **Configure**: Edit `cece_config.yaml` to specify your species and layers.
2.  **Run**:
    ```bash
    cd build
    ./example_driver
    ```

## Testing

### Run All Tests

```bash
cd build
ctest --output-on-failure
```

### Run Specific Test Categories

```bash
# Unit tests only
ctest -L "unit" --output-on-failure

# Integration tests
ctest -L "integration" --output-on-failure

# HEMCO parity tests
ctest -L "hemco" --output-on-failure
```

### Run Individual Tests

```bash
# Run a specific test
ctest -R test_driver_configuration --output-on-failure

# Run tests matching a pattern
ctest -R "driver" --output-on-failure
```

## Troubleshooting

### Build Issues

**Problem**: CMake cannot find ESMF
```
CMake Error: Could not find ESMF
```

**Solution**: Set the ESMF_ROOT environment variable:
```bash
export ESMF_ROOT=/path/to/esmf
cmake ..
```

**Problem**: Kokkos compilation fails
```
error: Kokkos requires C++17 or later
```

**Solution**: Ensure your compiler supports C++20:
```bash
cmake .. -DCMAKE_CXX_COMPILER=g++-10
```

### Runtime Issues

**Problem**: Data stream fails to read file
```
Error: Cannot open streams file /path/to/data.nc
```

**Solution**: Verify the file path in your `cece_data.streams` configuration exists and is readable:
```bash
ls -la /path/to/data.nc
```

**Problem**: ESMF field not found
```
Error: Field 'CO' not found in ImportState
```

**Solution**: Verify the field name matches the YAML configuration and is provided by the coupling component.

### Performance Issues

**Problem**: Slow execution on GPU
```
GPU kernel execution is slower than CPU
```

**Solution**:
1. Verify GPU is being used: Check Kokkos initialization output
2. Profile the code: Use Kokkos profiling tools
3. Check memory bandwidth: Ensure data is not being copied unnecessarily

## Performance Tuning

### CPU Performance

For multi-core CPU execution, set the number of OpenMP threads:
```bash
export OMP_NUM_THREADS=16
./build/bin/cece_nuopc_driver
```

### GPU Performance

For GPU execution, set the device ID:
```bash
export CECE_DEVICE_ID=0
./build/bin/cece_nuopc_driver
```

## Output Files

When running in standalone mode with output enabled, CECE writes NetCDF files to the configured output directory. Files follow the naming pattern:
```
cece_YYYYMMDD_HHmmss.nc
```

Each file contains:
- Time coordinate variable (seconds since start time)
- All configured emission species fields
- Optional diagnostic fields (if enabled)

Files are CF-1.8 compliant and can be inspected with standard tools:
```bash
ncdump -h cece_20240101_000000.nc
```

## Physics Schemes

CECE includes a suite of process-based physics schemes for computing emissions from natural and anthropogenic sources. Implementations are available in C++ (Kokkos) or through a Fortran bridge, depending on the scheme. The dust schemes (`dust`, `ginoux`, `fengsha`, `k14`) and MEGAN (`megan` and `megan3`) are supported only through their C++ implementations. Schemes are enabled and configured through the `physics_schemes` block in your YAML configuration.

| Scheme | Description | Documentation |
| --- | --- | --- |
| DMS | Dimethyl sulfide sea-air exchange fluxes | [DMS](dms.md) |
| Sea Salt (GEOS-12) | Size-resolved sea salt aerosol emissions (Gong 2003 + Jaeglé 2011 SST) | [Sea Salt](sea_salt.md) |
| Dust (Ginoux Legacy) | Single-bin mineral dust emissions (Ginoux 2001) | [Dust](dust.md) |
| Ginoux (GOCART2G) | Multi-bin dust emissions with Marticorena threshold | [Ginoux](ginoux.md) |
| FENGSHA | Physically-based saltation dust model with Fécan correction | [FENGSHA](fengsha.md) |
| K14 | Kok et al. (2014) dust scheme with full soil physics | [K14](k14.md) |
| MEGAN | Biogenic isoprene emissions (Model of Emissions of Gases and Aerosols from Nature) | [MEGAN](megan.md) |
| Lightning NOx | Lightning-produced NOx from convective cloud top height | [Lightning NOx](lightning_nox.md) |
| Soil NOx | Soil NOx from microbial nitrification/denitrification | [Soil NOx](soil_nox.md) |
| Volcano | Volcanic SO₂ point-source emissions with vertical distribution | [Volcano](volcano.md) |

For guidance on developing your own physics schemes, see the [Physics Scheme Development Guide](physics_scheme_development.md).

## Python Interface

CECE provides Python bindings through pybind11 that expose the full C++ core to Python with type-safe access, automatic memory management, and zero-copy NumPy interop.

```python
import cece
import numpy as np

config = cece.load_config("cece_config.yaml")
cece.initialize(config)

state = cece.CeceState(nx=144, ny=96, nz=72)
state.add_import_field("TEMPERATURE", np.asfortranarray(np.zeros((144, 96, 72))))

cece.compute(state, hour=12, day_of_week=3, month=7)
co_emissions = state.get_export_field("CO_EMIS")

cece.finalize()
```

To build with Python support, enable the `BUILD_PYTHON_BINDINGS` CMake option:

```bash
cmake .. -DBUILD_PYTHON_BINDINGS=ON
make -j$(nproc)
```

For the full API reference, configuration management, state handling, NumPy zero-copy details, and migration notes, see the [Python Bindings Documentation](python_bindings.md).

## Next Steps

- Read the [Developer Guide](developer_guide.md) for architecture details
- Check [Physics Scheme Development](physics_scheme_development.md) for adding new schemes
- Review [HEMCO Migration Guide](hemco_migration.md) for migrating from HEMCO
- See [Examples](examples.md) for common use cases
- Explore the [Python Bindings](python_bindings.md) for scripting and integration
- Browse individual [physics scheme docs](#physics-schemes) for algorithm details and configuration
