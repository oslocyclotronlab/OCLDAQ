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
| `storage` | C++ | Files, checksums | Not started; `readout` writes the files |
| `online` | C++ | The sort from XIA2tree, live histograms | Not started |
| `control` | Go | Web interface, run control, settings history, elogNG | Done, except elogNG and login |

One file will say where each service runs; by default everything is on
localhost. Data to `storage` is acknowledged, and kept on a local disk if the
network fails. Data to `online` and the scope can be dropped, so they can never
slow down the recording. Messages to elogNG are queued, so a run never waits for
the logbook.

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
drifted apart. The new `online` should use XIA2tree as a library, so that both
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

All clocks start at zero in a new run, so `online` must make a new `Pipeline` for
every run. The 3D histograms are not used online and are switched off
(`PipelineOptions::histograms_3d`). The rest are 11.5 GB in size, but
from Histogram v4.1.0, only the parts that are filled take memory.

If `online` cannot keep up, it skips data. It must then skip whole blocks of
events, and show how much was skipped.

## Time order

Today a fixed number of words is held back while sorting. Now an event is held
until every module has sent something newer (`daq/readout/time_sorter.h`). A
module without events is waited for at most 0.2 s. Events that still come too
late are written, and counted in the YAML file. XIA2tree relies on this order: it
drops events that are too late.

The limits, 0.1 ms and 0.2 s, are estimates. Check them on real modules: the
number of late events should be 0.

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
- **Slow offsets.** Every change of a `VOFFSET` sets all offsets in the module, at
  6 ms each: about 1.5 s to change all 16 channels of a module, and 6 s for 32.

- **Dependent parameters.** A new trigger rise time also changes the threshold,
  and a new filter range changes all filter lengths. When one parameter of a
  module is changed, we write all the others back to the values they had.

## To check at the lab

1. Boot every type of module we have, and compare `--save-settings` with the
   values in the current system.
2. Take a run with a pulser in several modules. Are the times equal, and is the
   number of late events 0?
3. Record at the highest rate for an hour. Do the FIFO counters stay at 0?
4. Convert an old `settings.set`. The SDK has a tool for it that we have not
   been able to test.
5. Switch the crate off during a run. Is the data up to then saved?
6. The web interface reads the counters of all modules once per second during a
   run. Does that lower the highest rate?

## Order of work

1. Readout: hardware layer, settings, files, event generator. **Done, without
   hardware.**
2. `control` with a web page to boot, change settings, and start and stop runs.
   **Done, without hardware.** Login is missing.
3. Scope: ADC traces, baselines, and traces from list-mode data.
4. `online`: receive data, sort with XIA2tree, and show histograms in the browser.
5. `storage` on another computer; elogNG.
6. Check at the lab next to the current system, then retire the old programs.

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
