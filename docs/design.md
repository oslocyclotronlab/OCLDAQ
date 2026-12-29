# Design of the new OCLDAQ

## Goals

- Use version 5 of XIA's PixieSDK, for the Pixie-16 modules we have. Rev H is
  not needed for now.
- A web interface only, instead of the Motif and Qt programs.
- No part of the software needs ROOT. Files are written with NoROOTo, histograms
  are from the Histogram library, and the web interface may use JSROOT to draw.
- Easy to run on one computer. Storage and online analysis can be moved to other
  computers on the network.
- Integration with elogNG.
- The functions of QtScope, and a view of traces from list-mode data.
- The code that talks to the hardware must be easy to read and check.

## Services

| Service | Language | Task | State |
|---|---|---|---|
| `readout` | C++ | The only program that touches the hardware; one per crate | Done, without hardware |
| `storage` | C++ | Copies the files to another computer, checksums | Done, without hardware; optional |
| `online` | C++ | The sort from XIA2tree, live histograms | Done, without hardware |
| `control` | Go | Web interface, run control, settings history, rates, elogNG | Done, without login |

Each program has options for the addresses of the others; by default everything
is on localhost. Data to `online` and the scope can be dropped, so they can never
slow down the recording. Messages to elogNG are queued, so a run never waits for
the logbook.

`readout` always writes the files on its own disk. `storage` asks for the parts it
does not have yet, also during a run, and writes the same files. So the recording
does not depend on the network, and nobody has to remember what was sent: the size
of a file tells where to continue. Each part has a checksum on the way, and is on
the disk before the next one is asked for. When the run has ended and everything is
there, the checksums of the files are written to `<run>.sha256`. A run with the
same name but another start time is never overwritten.

`online` gets the events from `GET /api/stream` of the readout: the file header
at the start of a run, then blocks of events in the order they are written, and
their place in the data. At most 64 MB waits for each listener. After that,
blocks are dropped, and the listener sees from the place how much is missing.

`control` finds out about runs from their files, not from the button that starts
them. So runs that start or end in another way, or while `control` is not running,
are also in the logbook. A key goes with every message, so elogNG does not write
it twice if the answer gets lost.

## Data files

Same events as today, with a small header in front (`daq/format/run_file.h`). It
has a magic word (`OCL-XIA\n`, at byte 16), the run name, the start time and a
list of the modules. The list is there because the meaning of some bits depends
on the type of module. Everything else is in `<run>.yml`: the results of the run,
and all XIA settings as read back from the modules. The YAML file can be loaded
as settings.

The header is itself a valid list-mode event, from crate 0, slot 0, where there
can be no module. Programs that do not know about it ignore it, like any channel
without a detector. This matters most for XIA2tree, which steps through a file by
event length without checking it. The only case that does not work is XIA2tree's
option to use the header length instead (`len_header`). That option is for old
files with shortened events, and is not needed for new files.

Checked with XIA2tree (main at 813e48d, and the branch tdr-format): 600 550
generated events, some with traces and QDC sums, in two files. All histograms
that were compared (1D and 2D) and the tree are identical to those from the same
events without a header.

Changes from today:

- Events are never split between two files (issue #25).
- Events are never shortened, so the length in the header is always right
  (issue #29).
- Existing data is never overwritten.

## Online and offline sorting

Today XIAonline has its own, older copy of the code in XIA2tree. The two have
drifted apart. The new `online` uses XIA2tree as a library, so that both
give the same spectra, with the same calibration file and user sort plugins.

Only the two ends are different online:

    offline   XIAReader (files) -> Calibrator \
                                                -> Task::Pipeline -> histograms
    online    events from readout, calibrated /

`Task::Pipeline` is everything from time-ordering to the analysis steps. It is on
the branch `online-sort` of XIA2tree, and XIA2tree itself uses it too. Other
programs link to `OCL::Sort`; `docs/architecture.md` there has an example.
Histograms can be read while they are filled, and hits do not wait for a full
batch. Tried with the event generator and time sorter from `daq/`: every
hit was in the spectra, which were updated during the run at 70 and at 120 000
hits per second.

All clocks start at zero in a new run, so `online` makes a new `Pipeline` for
every run. The 3D histograms are not used online and are switched off
(`PipelineOptions::histograms_3d`). The rest are 11.5 GB in size, but
from Histogram v4.1.0, only the parts that are filled take memory.

If `online` cannot keep up, it skips data. It must then skip whole blocks of
events, and show how much was skipped. With the event generator on a laptop, it
kept up with 360 000 events per second and used 20 % of one CPU core.

## Time order

Today a fixed number of words is held back while sorting. Now an event is held
until every module has sent something newer (`daq/readout/time_sorter.h`). A
module without events is waited for at most 0.2 s. Events that still come too
late are written, and counted in the YAML file. XIA2tree relies on this order: it
drops events that are too late.

The limits, 0.1 ms and 0.2 s, are estimates. Check them on real modules: the
number of late events should be 0.

## Scope

A page for one channel, or for all channels of a module as small plots:

- **ADC:** 8192 samples without a trigger, for setting offset and polarity. The
  step between samples (`XDT`) is at least 60 ns, or 80 ns in 250 MSPS modules,
  so fast pulses are not shown correctly. Can wait for a trace with a pulse.
- **Events:** traces from the data of the present run, with all samples. The
  readout looks for them in the sorted data, but only while somebody watches
  (`daq/readout/trace_monitor.h`). The channel must record traces. Not available
  for all channels at once.
- **Energies:** the histograms in the memory of one module, filled without saving
  data. The state is then `measuring`, and no run can be started.
- **Baselines:** 3640 values from the energy filter at a time, against time or
  collected in a histogram.

ADC traces and baselines need a control task in the module, so they are refused
during a run. They are queued like everything else that uses the crate, but do
not change its state. If a run is started in the meantime, it waits for them.

The tools of QtScope, calculated in the browser (`daq/control/static/analysis.js`):

- **Analyze:** the trigger filter, CFD and energy filter, calculated from an ADC
  or event trace. The filters can be changed without writing to the module, and
  then be used in the channel. Lengths are rounded to whole samples. Both filters
  are shown in ADC units: the trigger filter is an average, so that it can be
  compared to `TRIGGER_THRESHOLD`, and the flat top of the energy filter is the
  height of the pulse. The energy filter is from H. Tan et al., IEEE Trans. Nucl.
  Sci. 51 (2004) 1541. In 500 MSPS modules the CFD is fixed in the firmware, and
  is not what is shown.
- **Fits:** exponential decay, and a Gaussian alone, on a line or on a parabola.
  Histograms are fitted with the Poisson likelihood. For traces, the errors come
  from the spread around the curve. A fitted decay time can be tried in the
  energy filter.
- **Automatic settings:** offsets of a module, and the baseline cut of a channel,
  found by the SDK. They are saved in the settings history.
- Log scale, and saving as a picture or CSV.

Not made: the decay time finder of the SDK (the fit does this), and showing traces
from old files.

## What we learned about PixieSDK 5.3.0

From its source code and simulated modules, not yet from hardware:

- **Run leader.** Exactly one module must have bit 6 (chassis master) of
  `MODULE_CSRB` set, or runs are refused. We check this before a run.
- **All modules take part.** Modules are only started together if every module in
  the crate is in the run. So we always use all of them.
- **One start per program.** The SDK cannot be closed and opened again. The
  modules can be booted again, but the service must be restarted if a module is
  added or the crate has been switched off.
- **No checks of values.** Negative values are converted to something arbitrary.
  We refuse them.
- **Changed values.** The SDK rounds and limits without a message. We read
  everything back and report differences above 1 %.
- **Removed parameters.** `MODULE_CSRA` and `CHANNEL_CSRB` no longer exist.
- **JSON.** The SDK can only load settings from JSON. We give it an empty list,
  which means defaults, and write the values from our YAML file afterwards.
- **List-mode data.** The SDK has one thread per module, which moves the data from
  the module to a queue in memory; `readFifo()` only takes it from there. So we
  use this in every run, and it can be tuned under `fifo` in the settings. Its
  counters give the data rate of each module, the data that waits in memory,
  how often the FIFO of the module was full, and what was dropped. The page
  “Rates” shows them. The counter `overflows` is never changed by SDK 5.3.0.
- **Bandwidth.** The SDK also measures the data rate itself (`PixieSysControlGet`,
  `module.<slot>.run.bandwidth`), but only updates it when data arrives, so it
  does not go to 0 when the data stops. We calculate it from the counters.
- **No faster count rates.** The count rates per channel are not part of this; they
  are still read from the module's own counters with
  `Pixie16ReadStatisticsFromModule`.
- **Slow offsets.** Every change of a `VOFFSET` sets all offsets in the module, at
  6 ms each: about 1.5 s to change all 16 channels of a module, and 6 s for 32.

- **Dependent parameters.** A new trigger rise time also changes the threshold,
  and a new filter range changes all filter lengths. When one parameter of a
  module is changed, we write all the others back to the values they had.

- **Baselines.** `Pixie16ReadSglChanBaselines` does not check the length asked
  for; more than 3640 reads outside its memory. Rev H is not supported.
- **Baseline cut finder.** If `Pixie16BLcutFinder` fails, it writes the old cut to
  `Log2Bweight` instead of `BLcut`. Write our settings again after an error.
- **Reset delay.** `RESET_DELAY` belongs to the CFD: the wait after the fast
  trigger before the search for the zero crossing. From the release notes of the
  14 bit, 500 MSPS Rev F firmware r45761 (September 2021). It was fixed before,
  and pulses that are fast or close to the threshold often got a wrong time.
- **Run length.** The SDK sets `HOST_RT_PRESET`, after which a module stops by
  itself, to 10 s by default. We write 99999 s before every run, like the current
  system. The Programmer's Manual 1.40 says that it is only used by histogram
  runs, so list-mode runs are probably not limited. For histogram runs, the limit
  is 27 hours.
- **Histogram bit.** The User Manual 3.06 says that the firmware always fills the
  histograms, and ignores bit 7 of `CHANNEL_CSRA`.
- **`EMIN`** is `EnergyLow` in the module: the limit for "no trace for large
  pulses" (bit 17), not a lowest energy.

## To check at the lab

1. Boot every type of module we have, and compare `--save-settings` with the
   values in the current system.
2. Take a run with a pulser in several modules. Are the times equal, and is the
   number of late events 0?
3. Record at the highest rate for an hour. Do “FIFO full” and “Dropped” on the page
   “Rates” stay at 0, and is little data waiting in memory?
4. Convert an old `settings.set`. The SDK has a tool for it that we have not
   been able to test.
5. Switch the crate off during a run. Is the data up to then saved?
6. The web interface reads the counters of all modules once per second during a
   run. Does that lower the highest rate?
7. Take ADC traces and baselines, also after a run: `SYNCH_WAIT` is then still 1.
   Compare them with an oscilloscope, and check that the next run is normal.
8. Watch event traces during a run at the highest rate. Does it lower the rate?
9. Compare the analysis with QtScope for the same channel, and the height from the
   energy filter with the energies from the module.
10. Try the automatic offsets and baseline cut. Measure energies, and check that
    the next run is normal.
11. Take a run, and measure energies, for much longer than 10 s, because of
    `HOST_RT_PRESET`.
12. Turn off “Histogram” in one channel. Is its histogram still filled?
13. Compare the live histograms with those from XIA2tree for the same run, and with
    XIAonline. Is any data skipped at the highest rate?
14. Pull out the network cable to elogNG during a run. The entry must come when the
    cable is back.
15. Do the same with the cable to the storage computer. The run must go on, and the
    copy must be complete afterwards. Can the network follow at the highest rate?

## Order of work

1. Readout: hardware layer, settings, files, event generator. **Done, without
   hardware.**
2. `control` with a web page to boot, change settings, and start and stop runs.
   **Done, without hardware.** There is no login: it will only run on
   a small closed network.
3. Scope: ADC traces, energies, baselines, traces from list-mode data, and the tools
   of QtScope. **Done, without hardware.**
4. `online`: receive data, sort with XIA2tree, and show histograms in the browser.
   **Done, without hardware.**
5. Entries in elogNG. **Done**, tested with a local elogNG.
6. `storage` on another computer. **Done**, not tested between two computers.
7. Check at the lab next to the current system, then retire the old programs.

## Later: Rev H

Not needed for now, and not planned. The readout has basic support, tested only
with simulated modules. If we get Rev H modules:

- They use other address bits: 6 for the channel instead of 4. In a crate with
  older modules, two channels can get the same address: Rev H slot 2 channel 0
  looks like Rev F slot 8 channel 0. Give the Rev H modules CrateID 1, 2 or 3 and
  the others 0. The readout refuses to start a run if addresses overlap.
- XIA2tree and XIAonline cannot read their events. XIA2tree stops with
  `std::out_of_range`. The module list in the file header tells which layout to
  use.
- Ask XIA about 125 MSPS, which SDK 5.3.0 does not seem to support, and about the
  address layout at 500 MSPS and for firmware older than 46540.
