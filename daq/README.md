# OCLDAQ with PixieSDK 5

The new data acquisition. The design is in [docs/design.md](../docs/design.md).
Working so far: the readout, and a web interface to boot the modules, change
settings, start and stop runs, look at signals (the scope), live
histograms and count rates, copy the runs to another computer, and write in elogNG. It has only been tested with simulated modules.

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

`ocldaq-online` sorts with XIA2tree, which CMake also downloads. Add
`-DOCLDAQ_WITH_ONLINE=OFF` to build without it.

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

**There is no login**, so only use this on a closed network. The programs only
accept connections from the same computer, unless they are given another address.
To open the web interface from other computers on the network, start
`ocldaq-control` with `--listen 0.0.0.0:32021`. The readout can stay as it is, if
it runs on the same computer. From elsewhere, use an SSH tunnel:
`ssh -L 32021:127.0.0.1:32021 daq-computer`.

### Histograms

    build/ocldaq-online --calibration calibration.yml

This gets the events from the readout and sorts them with XIA2tree, so it gives
the same histograms, with the same calibration file and user sort. For the event
generator, use `daq/example-calibration.yml`. The file is read again for every
run. The histograms start from zero in every run, and stay until the next one. If
the sort is too slow, it skips data and the page says how much; the recorded data
is always complete. `ocldaq-online` can run on another computer, see `--help`;
tell `ocldaq-control` where it is with `--online`.

Saving all histograms as a ROOT file takes a few seconds, and `ocldaq-online` then
uses about 2 GB of memory until the next run.

### Rates

The page “Rates” has graphs of the count rate of every detector, for the last 10
minutes up to the last 7 days, and of the data from each module. “Triggers” is the
input count rate and “Events” the output count rate. A detector without any
trigger for 10 s during a run is marked.

The detectors and their names are from the calibration file of `ocldaq-online`
(`crate`, `slot`, `channel`, `type` and `detectorID`). `ocldaq-control` remembers
them, so `ocldaq-online` is only needed once, and after the file is changed.
Channels that are not in the file are shown with their slot and channel.

`ocldaq-control` measures once per second during runs, also when no page is open.
It keeps averages over 10 s in the folder given with `--rates`, in one file per
day: about 10 MB for a day with 80 channels. Old files are never deleted.

### Storage on another computer

    ocldaq-storage --output /data/runs --readout http://daq-computer:32020 \
                   --listen 0.0.0.0:32023

Run this on the computer that gets the data. It copies all runs that the readout
has, also while they are recorded. The readout must then accept connections from
the network (`--listen 0.0.0.0:32020`). To see how it goes on the page “Run”, start
`ocldaq-control` with `--storage http://storage-computer:32023`.

The readout always saves the runs on its own disk first. If the network or the
storage computer fails, the runs go on as normal, and the rest is copied later. A
run is complete when it has the file `<run>.sha256`. To check the files again:

    cd /data/runs/<run> && sha256sum -c <run>.sha256

Nothing is deleted automatically, so watch the free space on the DAQ computer.
Before you delete a run there, check that its state for storage is “copied”. If you
delete it on the storage computer first, it is copied again after a restart.

`ocldaq-storage` needs no PixieSDK: build with `-DOCLDAQ_WITH_PIXIESDK=OFF
-DOCLDAQ_WITH_ONLINE=OFF`. More than one can run at the same time, on different
computers, to have two copies.

### Logbook

    build/ocldaq-control --settings settings --logbook logbook.json

`logbook.json` tells where the logbook in elogNG is:

    {
      "address": "https://elog.example.org",
      "logbook": "ocl",
      "token_file": "elog-token"
    }

`logbook` is the short name in the address of the logbook. The file `elog-token`
has an API token with the role `author`; make one in elogNG, and only let
yourself read it (`chmod 600 elog-token`). If the logbook has attributes that must
be filled in, give them too: `"attributes": {"Type": "Run"}`.

Every run gets an entry when it ends, with the YAML file. If the list of runs is
turned on in the logbook, the run is also there from the start. Its pattern for
names must then allow the names of our runs. Plots, and all histograms as a ROOT
file, can be sent from the histogram page.

Messages are saved in the folder `logbook` next to `logbook.json` (or in
`"folder"`) and sent from there. If elogNG is away they wait, and the runs go on
as normal. The page “Logbook” shows what is waiting, and what elogNG refused.

### Without the web interface

Everything can also be done without the web interface. The commands are listed in
`readout/http_api.h`:

    curl http://127.0.0.1:32020/api/status
    curl -H 'Content-Type: application/json' -d '{}' http://127.0.0.1:32020/api/run/stop

## Where to find things

| Folder | Content |
|---|---|
| `hardware/` | **All contact with the modules.** `pixie_crate.cpp` is the only file that calls the PixieSDK. `parameters.cpp` checks and writes the settings. |
| `readout/` | The run: `run.cpp` has the main loop, `time_sorter.cpp` merges the modules. `trace_monitor.cpp` finds traces for the scope. `service.cpp` and `http_api.cpp` do what the web interface asks for. `event_stream.cpp` gives the events to `online/`. |
| `online/` | `ocldaq-online`. `follower.cpp` gets the events, `live_sort.cpp` sorts one run with XIA2tree, and `histogram_view.cpp` prepares what is shown. |
| `storage/` | `ocldaq-storage`. `copier.cpp` gets the files, through `readout/run_folders.cpp`. |
| `control/` | The web interface, in Go. `parameters.go` lists what is on the settings pages. `scope.go` and `static/scope.js` are the scope, with the plots in `plot.js`, and filters and fits in `analysis.js`. `online.go` and `static/histograms.js` are the histograms, `rates.go` and `static/rates.js` the rates, and `logbook.go` writes in elogNG. The look is that of elogNG. |
| `format/` | The list-mode words (`list_mode.h`) and data files (`run_file.h`). |
| `config/` | The settings and their YAML form. |
| `tools/` | `ocldaq-inspect`, which shows and checks a data file. |
