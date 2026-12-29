# OCLDAQ with PixieSDK 5

The new data acquisition. The design is in [docs/design.md](../docs/design.md).
Working so far: the readout, and a web interface to boot the modules, change
settings, start and stop runs, and look at signals (the scope). It has only been tested with simulated modules.

## Build

    git submodule update --init XIAonline/external/yaml-cpp
    export PLX_SDK_DIR=/path/to/broadcom_pci_pcie_sdk    # Linux only
    make -C $PLX_SDK_DIR/PlxApi                          # Linux only
    cmake -S daq -B build -G Ninja
    cmake --build build
    (cd daq/control && go build -o ../../build/ocldaq-control .)
    ctest --test-dir build -j6 --output-on-failure

This needs CMake 3.28, a C++20 compiler and Go 1.27. CMake downloads the PixieSDK
and three small libraries (cpp-httplib, nlohmann/json, doctest). Add `-DOCLDAQ_WITH_PIXIESDK=OFF` to build without the PixieSDK. On
macOS there is no driver, but everything else works.

## Try it without hardware

    build/ocldaq-readout --source generator --duration 10 --name test
    build/ocldaq-inspect test/test.data

`--source offline` uses XIA's own simulated modules. They accept settings, but
give no events. See `--help` for the other options.

## The web interface

Start the readout and the web interface, and open http://127.0.0.1:32021:

    build/ocldaq-readout --listen 127.0.0.1:32020 --source generator --output runs
    build/ocldaq-control --settings settings

Leave out `--source generator` to use the modules in the crate. `ocldaq-control`
can run on another computer; tell it where the readout is with `--readout`.

Every change of the settings is saved in the folder given with `--settings`, as a
file that `ocldaq-readout --settings` can also use.

**There is no login yet.** Both programs only accept connections from the same
computer, unless they are given another address. To use the web interface from
elsewhere, use an SSH tunnel: `ssh -L 32021:127.0.0.1:32021 daq-computer`.

Everything can also be done without the web interface. The commands are listed in
`readout/http_api.h`:

    curl http://127.0.0.1:32020/api/status
    curl -H 'Content-Type: application/json' -d '{}' http://127.0.0.1:32020/api/run/stop

## Where to find things

| Folder | Content |
|---|---|
| `hardware/` | **All contact with the modules.** `pixie_crate.cpp` is the only file that calls the PixieSDK. `parameters.cpp` checks and writes the settings. |
| `readout/` | The run: `run.cpp` has the main loop, `time_sorter.cpp` merges the modules. `trace_monitor.cpp` finds traces for the scope. `service.cpp` and `http_api.cpp` do what the web interface asks for. |
| `control/` | The web interface, in Go. `parameters.go` lists what is on the settings pages. `scope.go` and `static/scope.js` are the scope, with the plots in `plot.js`, and filters and fits in `analysis.js`. The look is that of elogNG. |
| `format/` | The list-mode words (`list_mode.h`) and data files (`run_file.h`). |
| `config/` | The settings and their YAML form. |
| `tools/` | `ocldaq-inspect`, which shows and checks a data file. |
