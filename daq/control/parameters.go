package main

import (
	"fmt"
	"math"
	"net/url"
	"strconv"
	"strings"
)

// This file describes the parameters as they are shown on the settings pages.
// The names, and what can be written, are decided by the readout
// (daq/hardware/parameters.cpp). The explanations are from the Pixie-16 User
// Manual 3.06, XIA's notes about the triggers, and the source of the PixieSDK
// 5.3. The groups are as in the old XIAConfigurator.

type Parameter struct {
	Name  string
	Label string
	Unit  string
	Hex   bool   // a bit mask
	Help  string // what it does
	// The range in clock cycles of the module, or 0, 0 if there is no simple one.
	Min, Max int
	Fields   []Field // the parts of a bit mask
}

// Field is a part of a bit mask.
type Field struct{ Bits, Help string }

// Bit is a bit of CHANNEL_CSRA or MODULE_CSRB.
type Bit struct {
	Number int
	Label  string
	Help   string
}

type Tab struct {
	ID, Title  string
	Help       []string // paragraphs
	Parameters []Parameter
	Bits       []Bit
	PileUp     bool // bits 15 and 16 of CHANNEL_CSRA, which belong together
	Ranges     bool // show the table of slow filter ranges
}

const (
	channelBits = "CHANNEL_CSRA"
	moduleBits  = "MODULE_CSRB"
	pileUpShift = 15
)

var pileUpChoices = []string{"Record all", "Reject pile-up", "Record all, trace only for pile-up", "Record only pile-up"}

var channelTabs = []Tab{
	{ID: "trigger", Title: "Trigger", Help: []string{
		"The trigger filter finds the pulses. It is the average of the newest samples minus the average of older samples, with a gap between them. There is a trigger when it goes above the threshold.",
		"Rise time and flat top together can be at most 127 clock cycles. The Scope can show the filter on a trace, and try other values.",
	}, Parameters: []Parameter{
		{Name: "TRIGGER_RISETIME", Label: "Rise time", Unit: "µs",
			Help: "How many samples are averaged. A longer rise time gives less noise, so that the threshold can be lower. A shorter one separates pulses that are close in time."},
		{Name: "TRIGGER_FLATTOP", Label: "Flat top", Unit: "µs",
			Help: "The gap between the two averages. A longer flat top makes it easier to find pulses that rise slowly."},
		{Name: "TRIGGER_THRESHOLD", Label: "Threshold", Unit: "ADC units",
			Help: "Set it as low as possible, just above the noise. Pulses below it are not found, and also disturb the baseline."},
	}},
	{ID: "energy", Title: "Energy", Ranges: true, Help: []string{
		"The energy filter measures the height of a pulse. It is slower than the trigger filter, and corrects for the decay of the pulse and for the baseline.",
		"The module is busy with a pulse for about 2 × (rise time + flat top). A second pulse closer than about rise time + flat top is pile-up, and then the energy is 0. For HPGe detectors, XIA suggests a rise time of 4–6 µs and a flat top of about 1 µs.",
		"The slow filter range on the Module register page decides which times are possible, for all channels of the module:",
	}, Parameters: []Parameter{
		{Name: "ENERGY_RISETIME", Label: "Rise time", Unit: "µs",
			Help: "A longer rise time gives better resolution, up to a point, but more pile-up and a lower highest rate."},
		{Name: "ENERGY_FLATTOP", Label: "Flat top", Unit: "µs",
			Help: "Must be longer than the slowest rise of the pulses. Otherwise the energy depends on the shape of the pulse."},
		{Name: "TAU", Label: "Decay time", Unit: "µs",
			Help: "The time in which the pulse from the preamplifier falls to 1/e. A wrong value gives worse resolution, most of all at high rates. The Scope can find it with a fit. The filter expects one exponential; if there are several, use the one that dominates."},
		{Name: "BINFACTOR", Label: "Bin factor",
			Help: "Only for the histogram in the module: the energy is divided by 2 to this power. The energy has 16 bits and the histogram 32768 bins, so 1 shows everything. From 1 to 6. The energies in the data files do not change."},
		{Name: "EMIN", Label: "Energy limit for traces",
			Help: "Used with “No trace for large pulses” (bit 17) on the Channel register page: no trace is written if the energy is above this. The name EMIN is from an old plan to cut away low energies, which XIA never made. The module calls it EnergyLow."},
		{Name: "INTEGRATOR", Label: "Integrator",
			Help: "0: normal. 1: only the sum over the flat top, for scintillators. 2: without the sum over the flat top, for pulses that are steps. XIA's manual says that this is not implemented, so leave it at 0."},
	}},
	{ID: "baseline", Title: "Baseline", Help: []string{
		"The module measures the baseline of the energy filter all the time between pulses, and subtracts the average from the energies. The Scope shows these measurements, and can set the offset and the baseline cut automatically.",
	}, Parameters: []Parameter{
		{Name: "VOFFSET", Label: "Offset", Unit: "V",
			Help: "Added to the input signal, from -1.5 to 1.5 V. The signal without pulses should be at about 10 % of the ADC range, so that there is room for drift and undershoot, and the largest pulses still fit."},
		{Name: "BASELINE_PERCENT", Label: "Wanted level", Unit: "%",
			Help: "Where “Adjust offsets” in the Scope puts the signal without pulses, in percent of the ADC range (1–99). It has no effect by itself."},
		{Name: "BASELINE_AVERAGE", Label: "Average",
			Help: "How much the baseline is averaged: a new measurement counts about 1/2 to the power of this. A larger value gives less noise, but follows changes more slowly. From 0 to 16; XIA found 3 or 4 to be best for most detectors."},
		{Name: "BLCUT", Label: "Cut",
			Help: "Baselines further than this from the average are not used, because there is probably a small pulse in them. About 3 standard deviations of the baselines is right. 0 uses all. “Find the baseline cut” in the Scope measures it. Do that again after changing the energy filter or the input relay."},
	}},
	{ID: "cfd", Title: "CFD", Help: []string{
		"The CFD gives a time between the samples, which does not depend on the height of the pulse. It is calculated from the trigger filter F: F(t) × (1 − scale/8) − F(t − delay). The time is where this goes from positive to negative. Turn it on with “CFD on” (bit 10) on the Channel register page.",
		"If there is no such point soon enough after the trigger, the module gives up. The event is then marked as “CFD forced”, and only has the time of the trigger.",
		"In 500 MSPS modules, the delay, scale and filter lengths of the CFD are fixed: sums of 5 samples, a delay of 5 samples, and no scaling. Only the threshold and the reset delay are used there.",
	}, Parameters: []Parameter{
		{Name: "CFDDelay", Label: "Delay", Unit: "µs", Min: 1, Max: 63,
			Help: "The time between the two parts. Not used by 500 MSPS modules."},
		{Name: "CFDScale", Label: "Scale",
			Help: "A whole number from 0 to 7. The first part is multiplied by 1 − scale/8, so 0 gives the full size and 7 gives 1/8. Not used by 500 MSPS modules."},
		{Name: "CFDThresh", Label: "Threshold",
			Help: "Prevents that noise before the pulse is taken as the time. From 1 to 65535. If it is too high, many events are marked as “CFD forced”."},
		{Name: "RESET_DELAY", Label: "Reset delay", Unit: "µs", Min: 0, Max: 255,
			Help: "How long to wait after the trigger before the search for the time starts. It is only necessary to change it if the CFD would cross zero before the trigger. Used by 14 bit, 500 MSPS Rev F modules with firmware from September 2021 or later (r45761). Older firmware always waited 7 cycles, and then missed the right point for fast or small pulses."},
	}},
	{ID: "qdc", Title: "QDC", Help: []string{
		"Eight sums of the samples, one after the other without gaps, for pulse shape analysis. Turn them on with “QDC” (bit 9) on the Channel register page.",
		"The first sum starts the trace delay (on the Traces page) before the trigger, or before the time from the CFD if that is on. In 500 MSPS modules, the lengths are in steps of 10 ns.",
	}, Parameters: []Parameter{
		{Name: "QDCLen0", Label: "Length 0", Unit: "µs", Help: "Usually the part before the pulse, for the baseline."},
		{Name: "QDCLen1", Label: "Length 1", Unit: "µs"},
		{Name: "QDCLen2", Label: "Length 2", Unit: "µs"}, {Name: "QDCLen3", Label: "Length 3", Unit: "µs"},
		{Name: "QDCLen4", Label: "Length 4", Unit: "µs"}, {Name: "QDCLen5", Label: "Length 5", Unit: "µs"},
		{Name: "QDCLen6", Label: "Length 6", Unit: "µs"}, {Name: "QDCLen7", Label: "Length 7", Unit: "µs"},
	}},
	{ID: "traces", Title: "Traces", Help: []string{
		"Traces are samples of the pulse, written in the event. Turn them on with “Traces” (bit 8) on the Channel register page. They give much more data.",
	}, Parameters: []Parameter{
		{Name: "TRACE_LENGTH", Label: "Length", Unit: "µs",
			Help: "The whole trace. In steps of 2 samples, or 10 samples in 500 MSPS modules. XIA recommends steps of 20 ns there."},
		{Name: "TRACE_DELAY", Label: "Delay", Unit: "µs", Min: 0, Max: 1023,
			Help: "How much of the trace is before the trigger. Cannot be longer than the trace. The QDC sums start at the same place, also without traces."},
		{Name: "XDT", Label: "Scope step", Unit: "µs",
			Help: "Only for ADC traces in the Scope: the time between two samples. At least 0.06 µs, or 0.08 µs in 250 MSPS modules, and in steps of the same size."},
	}},
	{ID: "timing", Title: "Timing", Help: []string{
		"These are for coincidences, vetoes and external triggers. Every channel makes a short pulse when it triggers, and sends it to the part of the module that decides (the “System FPGA”). From there, a validation trigger comes back. An event is only accepted if the trigger of the channel is inside the validation trigger.",
		"The way back takes time. So the signal in the channel is delayed (external delay), and the validation trigger is made longer (the stretches).",
		"Example: record only if at least two channels in this module trigger within a time W. Set fast trigger length, channel trigger stretch and external delay to W, and fast trigger delay to 0. On the Channel register page, turn on “Require channel validation” (bit 13), and set multiplicity mask L to 0x0000FFFF and H to 0x00800000.",
	}, Parameters: []Parameter{
		{Name: "FASTTRIGBACKLEN", Label: "Fast trigger length", Unit: "µs", Min: 1, Max: 4095,
			Help: "The length of the trigger that this channel sends for coincidences and to other modules. Two channels are in coincidence if these overlap, so this is the coincidence window."},
		{Name: "FtrigoutDelay", Label: "Fast trigger delay", Unit: "µs", Min: 0, Max: 511,
			Help: "Delays the trigger that this channel sends. Use it to line up detectors with different delays. It does not delay the signal in the channel itself."},
		{Name: "ExternDelayLen", Label: "External delay", Unit: "µs", Min: 0, Max: 511,
			Help: "Delays the signal and the trigger inside this channel, like a long cable, so that a validation trigger has time to arrive. The trigger that is sent for coincidences is not delayed."},
		{Name: "ExtTrigStretch", Label: "External trigger stretch", Unit: "µs", Min: 1, Max: 4095,
			Help: "The length of the module validation trigger. Only used with “Require module validation” (bit 11)."},
		{Name: "ChanTrigStretch", Label: "Channel trigger stretch", Unit: "µs", Min: 1, Max: 4095,
			Help: "The length of the channel validation trigger. Only used with “Require channel validation” (bit 13)."},
		{Name: "VetoStretch", Label: "Veto stretch", Unit: "µs", Min: 1, Max: 4095,
			Help: "The length of the veto. Only used with “Veto” (bit 6)."},
	}},
	{ID: "channel", Title: "Channel register", PileUp: true, Help: []string{
		"Channel control register A (CHANNEL_CSRA), with the numbers of the bits, and the masks for coincidences.",
		"The channel validation trigger is chosen with multiplicity mask H, and can be: at least N triggers in a group of channels; a coincidence, with a separate number for this module and each neighbour; a group trigger; or an external fast trigger together with the trigger of the channel. The module validation trigger is chosen on the Module register page.",
	}, Bits: []Bit{
		{0, "Module fast trigger", "On: the channel is triggered by the module fast trigger, also when it has no pulse itself. Use it to record several channels together. Off: see bit 18."},
		{1, "Module validation from front panel", "On: use the module gate input on the front panel. Off: use the module validation trigger from the System FPGA."},
		{2, "Enabled", "The channel is recorded. When off, it still sends its triggers for coincidences, but gives no data, and does not update its baseline."},
		{3, "Channel validation from front panel", "On: use the channel gate input on the front panel. Off: use the channel validation trigger from the System FPGA."},
		{4, "Stop when any is full", "On: stop taking data when the memory for traces or headers of any channel in the system is full, so that all channels lose the same time. Off: only stop when the memory of this channel is full."},
		{5, "Invert signal", "For negative pulses. The filters need pulses that go up. The Scope shows the signal after this."},
		{6, "Veto", "The triggers of the channel are stopped during a veto. Bits 19 and 20 choose where the vetoes come from."},
		{7, "Histogram", "Fill the histogram of energies in the module. According to XIA's manual, the firmware always does this, and ignores the bit."},
		{8, "Traces", "Write the trace in every event. See the Traces page."},
		{9, "QDC", "Write the eight QDC sums in every event. See the QDC page."},
		{10, "CFD on", "Use the CFD for the time of the event. Traces and QDC sums are then also placed after this time. See the CFD page."},
		{11, "Require module validation", "Only record when the module validation trigger is there at the same time as the trigger of the channel."},
		{12, "Energy sums", "Write the three raw sums of the energy filter, and the baseline, in every event."},
		{13, "Require channel validation", "Only record when the channel validation trigger is there at the same time as the trigger of the channel."},
		{14, "Input relay", "On: the signal is not attenuated. Off: it is reduced to 1/4, for signals that are too large. Check the offset and the baseline cut after a change."},
		{17, "No trace for large pulses", "Do not write the trace if the energy is above “Energy limit for traces” on the Energy page."},
		{18, "Trigger on channel validation", "Only when bit 0 is off. On: the channel is triggered by the channel validation trigger. Off: by its own pulses, which is normal."},
		{19, "Channel veto from trigger", "On: the channel validation trigger is the veto. Off: the channel gate input on the front panel."},
		{20, "Module veto from trigger", "On: the module validation trigger is the veto. Off: the module gate input on the front panel."},
		{21, "External time", "Write the 48 bit time of an external clock in every event."},
	}, Parameters: []Parameter{
		{Name: "MultiplicityMaskL", Label: "Multiplicity mask L", Hex: true,
			Help: "The channels that count for the channel validation trigger of this channel. A bit that is 1 includes the channel. The triggers of the neighbours must be sent here by “Fast triggers to neighbours” in those modules.",
			Fields: []Field{
				{"0–15", "Channels 0–15 of this module"},
				{"16–31", "Channels 0–15 of the module to the right"},
			}},
		{Name: "MultiplicityMaskH", Label: "Multiplicity mask H", Hex: true,
			Help: "The rest of the channels, and how they are used.",
			Fields: []Field{
				{"0–15", "Channels 0–15 of the module to the left"},
				{"16", "1: multiplicity, the number of triggers from all three modules together. 0: coincidence, a separate number for each module"},
				{"17–21", "Multiplicity: the lowest number of triggers, 0–31"},
				{"22–24", "Coincidence: the lowest number from this module, 0–7"},
				{"25–27", "Coincidence: the lowest number from the module to the right, 0–7"},
				{"28–30", "Coincidence: the lowest number from the module to the left, 0–7"},
				{"31", "0: use multiplicity or coincidence. 1: use the group trigger or the external fast trigger, as chosen in TrigConfig2"},
			}},
	}},
}

const groupHelp = "Every group of four channels (0–3, 4–7, 8–11 and 12–15) has a group trigger, 0 to 3. It is the trigger of one channel, in this module or in a neighbour."

var moduleTab = Tab{ID: "module", Title: "Module register", Ranges: true, Help: []string{
	"Settings for the whole module. The slow filter range decides which times the energy filters can have:",
}, Parameters: []Parameter{
	{Name: "SLOW_FILTER_RANGE", Label: "Slow filter range",
		Help: "From 1 to 6. The samples are averaged before the energy filter, in groups of 2 to this power. Use the smallest range that allows the rise time you need: larger ranges have longer steps, and measure the energy at a less exact time. When this is changed, the filter times are written again, so check them afterwards."},
	{Name: "FAST_FILTER_RANGE", Label: "Fast filter range", Help: "The same for the trigger filter. Only 0 is possible."},
	{Name: "CrateID", Label: "Crate ID", Help: "Written in every event, to separate the crates if there are several."},
	{Name: "FastTrigBackplaneEna", Label: "Fast triggers to neighbours", Hex: true,
		Help: "Which channels send their triggers to the modules next to this one. Two neighbours share 16 lines, one for each channel number. Only one of the two may use a line, so never set the same channel in both.",
		Fields: []Field{
			{"0–15", "Channels 0–15 to the module on the left"},
			{"16–31", "Channels 0–15 to the module on the right"},
		}},
	{Name: "TrigConfig0", Label: "TrigConfig0", Hex: true,
		Help: "Where the module triggers come from, and test signals on the front panel.",
		Fields: []Field{
			{"0–3", "The channel that gives the internal fast trigger"},
			{"4–7", "External fast trigger. 0: front panel, 1: internal fast trigger, 2: any channel of the module, 3: LVDS input on the front panel, 4: the channel validation trigger chosen in TrigConfig2"},
			{"8–11", "The channel that gives the internal validation trigger"},
			{"12–14", "Which group of test signals to send to the front panel, 0 or 1"},
			{"15", "1: send test signals to the front panel"},
			{"16–19", "The channel that the test signals come from"},
			{"20–23", "The last test output. 0: validation trigger in, 1: fast trigger in, 2: memory full, 3: all modules ready, 4: front panel fast trigger, 5: LVDS fast trigger, 6: front panel validation trigger, 7: LVDS validation trigger, 8: channel validation trigger of any channel"},
			{"24–25", "Module fast trigger. 0: external fast trigger of this module, 1: from the run leader, 2: from the director, 3: from any module in the crate"},
			{"26–27", "Module validation trigger. The same choices, for the external validation trigger"},
			{"28–31", "External validation trigger. The same choices as in bits 4–7, with the internal validation trigger for 1"},
		}},
	{Name: "TrigConfig1", Label: "TrigConfig1", Hex: true, Help: groupHelp,
		Fields: []Field{
			{"0–3", "Group 0: channel in this module"}, {"4–7", "Group 0: channel in the module to the right"}, {"8–11", "Group 0: channel in the module to the left"},
			{"12–15", "Group 1: channel in this module"}, {"16–19", "Group 1: channel in the module to the right"}, {"20–23", "Group 1: channel in the module to the left"},
			{"24–27", "Group 2: channel in this module"}, {"28–31", "Group 2: channel in the module to the right"},
		}},
	{Name: "TrigConfig2", Label: "TrigConfig2", Hex: true, Help: "The rest of the group triggers, and how they are used.",
		Fields: []Field{
			{"0–3", "Group 2: channel in the module to the left"},
			{"4–7", "Group 3: channel in this module"}, {"8–11", "Group 3: channel in the module to the right"}, {"12–15", "Group 3: channel in the module to the left"},
			{"16–23", "Two bits for each group, from group 0. 0 or 3: use the channel in this module, 1: in the module to the right, 2: in the module to the left"},
			{"24–27", "One bit for each group, from group 0. 1: use the group trigger. 0: use the external fast trigger together with the trigger of the channel. Only for channels where bit 31 of multiplicity mask H is 1"},
			{"28–31", "The channel whose validation trigger can be used as module trigger (choice 4 in TrigConfig0)"},
		}},
	{Name: "TrigConfig3", Label: "TrigConfig3", Hex: true, Help: "Not used by the standard firmware."},
}, Bits: []Bit{
	{0, "Pull-ups", "For the trigger lines on the backplane, which are then high when nobody uses them. Turn it on in one module per crate, usually the run leader."},
	{4, "Director", "Sends triggers and run signals to all crates. Only one module in all crates may have this, and only if there are several crates."},
	{6, "Run leader (chassis master)", "Sends triggers and run signals to the crate, and starts the runs. Exactly one module must have this."},
	{7, "Swap front panel fast trigger", "Take the external fast trigger from the input for the validation trigger. For cables that have been swapped."},
	{8, "Swap front panel validation trigger", "Take the external validation trigger from the input for the fast trigger."},
	{10, "Use the inhibit signal", "A run does not start before the external inhibit signal is low."},
	{11, "Several crates", "Use the run signals that are shared by all crates. Off: those of this crate."},
	{12, "Sort events", "Sort the events of the module by time before they are read out. All 16 channels must then have the same settings."},
	{13, "Fast triggers to the backplane", "Send the triggers of the 16 channels to lines that all modules can see. Only one module may do this in each segment of the crate."},
}}

// clock gives the length of a clock cycle in ns. All lengths are whole cycles.
func (m Module) clock() int {
	if m.ADCMsps == 125 || m.ADCMsps == 250 {
		return 8
	}
	return 10
}

func microseconds(ns int) string { return strconv.FormatFloat(float64(ns)/1000, 'f', -1, 64) }

// Range describes the possible values in a module, or is empty.
func (p Parameter) Range(m Module) string {
	limit := p.Max
	if limit == 0 {
		return ""
	}
	// Modules before Rev F have less memory for the delays.
	if (p.Name == "ExternDelayLen" || p.Name == "FtrigoutDelay") && m.Revision < "F" {
		limit = 255
	}
	return fmt.Sprintf("%s – %s µs in steps of %s µs", microseconds(p.Min*m.clock()), microseconds(limit*m.clock()), microseconds(m.clock()))
}

// FilterRange is a row in the table of slow filter ranges, in µs.
type FilterRange struct {
	Number                                 int
	Step, MinRiseTime, MinFlatTop, Longest string
	Current                                bool
}

func filterRanges(m Module, current uint32) []FilterRange {
	var list []FilterRange
	for n := 1; n <= 6; n++ {
		step := m.clock() << n
		list = append(list, FilterRange{Number: n, Step: microseconds(step), MinRiseTime: microseconds(2 * step),
			MinFlatTop: microseconds(3 * step), Longest: microseconds(127 * step), Current: uint32(n) == current})
	}
	return list
}

func findTab(id string) (Tab, bool) {
	for _, tab := range append(channelTabs, moduleTab) {
		if tab.ID == id {
			return tab, true
		}
	}
	return Tab{}, false
}

// Text shows a value as in the form. Values in the modules are rounded to what
// the hardware can do, so more than 7 digits are only noise.
func (p Parameter) Text(value float64) string {
	switch {
	case p.Hex:
		return fmt.Sprintf("0x%08X", uint32(value))
	case value == math.Trunc(value) && math.Abs(value) < 1e15:
		return strconv.FormatFloat(value, 'f', -1, 64)
	default:
		return strconv.FormatFloat(value, 'g', 7, 64)
	}
}

// Parse understands both 0.5 and 0,5.
func (p Parameter) Parse(text string) (float64, error) {
	text = strings.ReplaceAll(strings.TrimSpace(text), ",", ".")
	if strings.HasPrefix(strings.ToLower(text), "0x") {
		value, err := strconv.ParseUint(text[2:], 16, 32)
		if err != nil {
			return 0, fmt.Errorf("%s: %q is not a number", p.Label, text)
		}
		return float64(value), nil
	}
	value, err := strconv.ParseFloat(text, 64)
	if err != nil || math.IsNaN(value) || math.IsInf(value, 0) {
		return 0, fmt.Errorf("%s: %q is not a number", p.Label, text)
	}
	return value, nil
}

// Names of the fields in the forms.
func parameterField(name string, channel int) string { return fmt.Sprintf("p.%s.%d", name, channel) }
func bitField(bit, channel int) string               { return fmt.Sprintf("b.%d.%d", bit, channel) }
func pileUpField(channel int) string                 { return fmt.Sprintf("pileup.%d", channel) }

func setBit(mask uint32, bit int, on bool) uint32 {
	if on {
		return mask | 1<<bit
	}
	return mask &^ (1 << bit)
}

// newBits gives the bit mask after the changes in the form.
func (t Tab) newBits(form url.Values, channel int, mask uint32) (uint32, error) {
	for _, bit := range t.Bits {
		mask = setBit(mask, bit.Number, form.Has(bitField(bit.Number, channel)))
	}
	if t.PileUp {
		choice, err := strconv.ParseUint(form.Get(pileUpField(channel)), 10, 32)
		if err != nil || choice >= uint64(len(pileUpChoices)) {
			return 0, fmt.Errorf("channel %d: unknown choice for pile-up", channel)
		}
		mask = mask&^(3<<pileUpShift) | uint32(choice)<<pileUpShift
	}
	return mask, nil
}

// newValue gives the value from the form. If the text is still what was shown,
// the old value is kept with all its digits.
func (p Parameter) newValue(form url.Values, channel int, old float64) (float64, error) {
	text := form.Get(parameterField(p.Name, channel))
	if text == p.Text(old) {
		return old, nil
	}
	return p.Parse(text)
}

// ChannelChanges compares a form with the parameters of a module. The result
// has only the parameters that must be written, and is empty if there are none.
func (t Tab) ChannelChanges(form url.Values, module ModuleSettings) (ModuleSettings, error) {
	changes := ModuleSettings{Slot: module.Slot, Channels: map[string][]float64{}}
	compare := func(name string, newValue func(channel int, old float64) (float64, error)) error {
		values := make([]float64, len(module.Channels[name]))
		changed := false
		for channel, old := range module.Channels[name] {
			value, err := newValue(channel, old)
			if err != nil {
				return fmt.Errorf("channel %d: %w", channel, err)
			}
			values[channel] = value
			changed = changed || value != old
		}
		if changed {
			changes.Channels[name] = values
		}
		return nil
	}
	for _, p := range t.Parameters {
		if err := compare(p.Name, func(channel int, old float64) (float64, error) {
			return p.newValue(form, channel, old)
		}); err != nil {
			return changes, err
		}
	}
	if len(t.Bits) > 0 || t.PileUp {
		if err := compare(channelBits, func(channel int, old float64) (float64, error) {
			mask, err := t.newBits(form, channel, uint32(old))
			return float64(mask), err
		}); err != nil {
			return changes, err
		}
	}
	return changes, nil
}

// ModuleChanges is the same for the parameters of the module itself.
func (t Tab) ModuleChanges(form url.Values, module ModuleSettings) (ModuleSettings, error) {
	changes := ModuleSettings{Slot: module.Slot, Parameters: map[string]uint32{}}
	for _, p := range t.Parameters {
		old := module.Parameters[p.Name]
		value, err := p.newValue(form, 0, float64(old))
		if err != nil {
			return changes, err
		}
		if value < 0 || value > math.MaxUint32 || value != math.Trunc(value) {
			return changes, fmt.Errorf("%s: %s is not a whole number from 0 to 4294967295", p.Label, form.Get(parameterField(p.Name, 0)))
		}
		if uint32(value) != old {
			changes.Parameters[p.Name] = uint32(value)
		}
	}
	mask, err := t.newBits(form, 0, module.Parameters[moduleBits])
	if err != nil {
		return changes, err
	}
	if mask != module.Parameters[moduleBits] {
		changes.Parameters[moduleBits] = mask
	}
	return changes, nil
}
