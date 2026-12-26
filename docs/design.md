# Design of the new OCLDAQ

## Goals

- Use version 5 of XIA's PixieSDK, for all Pixie-16 modules (Rev B to H).
- A web interface only, instead of the Motif and Qt programs.
- Easy to run on one computer. Storage and online analysis can be moved to other
  computers on the network.
- Integration with elogNG.
- The functions of QtScope, and a view of traces from list-mode data.
- The code that talks to the hardware must be easy to read and check.

## Services

| Service | Language | Task | State |
|---|---|---|---|
| `readout` | C++ | The only program that touches the hardware; one per crate | Command line only |
| `storage` | C++ | Files, checksums | Not started; `readout` writes the files |
| `online` | C++ | Today's XIAReader sort, histograms | Not started |
| `control` | Go | Web interface, run control, settings history, elogNG | Not started |

One file will say where each service runs; by default everything is on
localhost. Data to `storage` is acknowledged, and kept on a local disk if the
network fails. Data to `online` and the scope can be dropped, so they can never
slow down the recording. Messages to elogNG are queued, so a run never waits for
the logbook.

## Data files

Same events as today, with a small header in front (`daq/format/run_file.h`). It
starts with `OCL-XIA\n` and has the run name, the start time and a list of the
modules. The list is there because the meaning of some bits depends on the type
of module. Everything else is in `<run>.yml`: the results of the run, and all
XIA settings as read back from the modules. The YAML file can be loaded as
settings.

Changes from today:

- Events are never split between two files (issue #25).
- Events are never shortened, so the length in the header is always right
  (issue #29).
- Existing data is never overwritten.

The unpacker in XIAonline skips the header by itself, and can read the new files
as they are. It does not know the address layout of Rev H.

## Time order

Today a fixed number of words is held back while sorting. Now an event is held
until every module has sent something newer (`daq/readout/time_sorter.h`). A
module without events is waited for at most 0.2 s. Events that still come too
late are written, and counted in the YAML file.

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

### Rev H together with older modules

Rev H uses 6 bits for the channel instead of 4, and moves the slot and crate
bits. In the same crate, two channels can then get the same address: Rev H slot 2
channel 0 looks like Rev F slot 8 channel 0. The solution is to give the Rev H
modules CrateID 1, 2 or 3, and the others 0. The readout refuses to start a run
if addresses overlap.

## To check at the lab

1. Boot every type of module we have, and compare `--save-settings` with the
   values in the current system.
2. Rev H: the address layout at 500 MSPS and firmware older than 46540, and
   whether SDK 5.3.0 supports 125 MSPS. The source code suggests it does not.
   Ask XIA.
3. Take a run with a pulser in several modules. Are the times equal, and is the
   number of late events 0?
4. Record at the highest rate for an hour. Do the FIFO counters stay at 0?
5. Convert an old `settings.set`. The SDK has a tool for it that we have not
   been able to test.
6. Switch the crate off during a run. Is the data up to then saved?

## Order of work

1. Readout: hardware layer, settings, files, event generator. **Done, without
   hardware.**
2. `control` with a web page to boot, change settings, and start and stop runs.
3. Scope: ADC traces, baselines, and traces from list-mode data.
4. `online`: histograms in the browser, using today's sort.
5. `storage` on another computer; elogNG.
6. Check at the lab next to the current system, then retire the old programs.
