# OCLDAQ with PixieSDK 5

The new data acquisition. The design is in [docs/design.md](../docs/design.md).
Working so far: the readout, controlled from the command line. It has only been
tested with simulated modules.

## Build

    git submodule update --init XIAonline/external/yaml-cpp
    export PLX_SDK_DIR=/path/to/broadcom_pci_pcie_sdk    # Linux only
    make -C $PLX_SDK_DIR/PlxApi                          # Linux only
    cmake -S daq -B build -G Ninja
    cmake --build build
    ctest --test-dir build -j6 --output-on-failure

This needs CMake 3.28 and a C++20 compiler. CMake downloads the PixieSDK and
doctest. Add `-DOCLDAQ_WITH_PIXIESDK=OFF` to build without the PixieSDK. On
macOS there is no driver, but everything else works.

## Try it without hardware

    build/ocldaq-readout --source generator --duration 10 --name test
    build/ocldaq-inspect test/test.data

`--source offline` uses XIA's own simulated modules. They accept settings, but
give no events. See `--help` for the other options.

## Where to find things

| Folder | Content |
|---|---|
| `hardware/` | **All contact with the modules.** `pixie_crate.cpp` is the only file that calls the PixieSDK. `parameters.cpp` checks and writes the settings. |
| `readout/` | The run: `run.cpp` has the main loop, `time_sorter.cpp` merges the modules. |
| `format/` | The list-mode words (`list_mode.h`) and data files (`run_file.h`). |
| `config/` | The settings and their YAML form. |
| `tools/` | `ocldaq-inspect`, which shows and checks a data file. |
