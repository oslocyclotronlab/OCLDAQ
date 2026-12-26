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
// (daq/hardware/parameters.cpp).

type Parameter struct {
	Name  string
	Label string
	Unit  string
	Hex   bool // a bit mask
}

// Bit is a bit of CHANNEL_CSRA or MODULE_CSRB.
type Bit struct {
	Number int
	Label  string
	Hint   string
}

type Tab struct {
	ID, Title  string
	Parameters []Parameter
	Bits       []Bit
	PileUp     bool // bits 15 and 16 of CHANNEL_CSRA, which belong together
}

const (
	channelBits = "CHANNEL_CSRA"
	moduleBits  = "MODULE_CSRB"
	pileUpShift = 15
)

var pileUpChoices = []string{"Record all", "Reject pile-up", "Record all, trace only for pile-up", "Record only pile-up"}

var channelTabs = []Tab{
	{ID: "input", Title: "Input", Parameters: []Parameter{
		{Name: "VOFFSET", Label: "Offset", Unit: "V"},
		{Name: "TAU", Label: "Decay time", Unit: "µs"},
		{Name: "INTEGRATOR", Label: "Integrator"},
	}, Bits: []Bit{
		{2, "Enabled", "The channel is read out"},
		{5, "Polarity", "Input signal polarity"},
		{14, "Input relay", "Connects the input relay, which changes the gain"},
	}},
	{ID: "trigger", Title: "Trigger", Parameters: []Parameter{
		{Name: "TRIGGER_RISETIME", Label: "Rise time", Unit: "µs"},
		{Name: "TRIGGER_FLATTOP", Label: "Flat top", Unit: "µs"},
		{Name: "TRIGGER_THRESHOLD", Label: "Threshold", Unit: "ADC units"},
	}},
	{ID: "energy", Title: "Energy", Parameters: []Parameter{
		{Name: "ENERGY_RISETIME", Label: "Rise time", Unit: "µs"},
		{Name: "ENERGY_FLATTOP", Label: "Flat top", Unit: "µs"},
		{Name: "BLCUT", Label: "Baseline cut"},
		{Name: "BASELINE_PERCENT", Label: "Baseline", Unit: "%"},
		{Name: "BASELINE_AVERAGE", Label: "Baseline average"},
		{Name: "EMIN", Label: "Minimum energy"},
		{Name: "BINFACTOR", Label: "Bin factor"},
		{Name: "RESET_DELAY", Label: "Reset delay", Unit: "µs"},
	}, Bits: []Bit{
		{7, "Histogram", "Histogram energies in the module"},
		{12, "Energy sums", "Write raw energy sums and baseline in every event"},
	}, PileUp: true},
	{ID: "cfd", Title: "CFD", Parameters: []Parameter{
		{Name: "CFDDelay", Label: "Delay", Unit: "µs"},
		{Name: "CFDScale", Label: "Scale"},
		{Name: "CFDThresh", Label: "Threshold"},
	}, Bits: []Bit{{10, "CFD on", "Use the CFD for the time of the event"}}},
	{ID: "qdc", Title: "QDC", Parameters: []Parameter{
		{Name: "QDCLen0", Label: "Length 0", Unit: "µs"}, {Name: "QDCLen1", Label: "Length 1", Unit: "µs"},
		{Name: "QDCLen2", Label: "Length 2", Unit: "µs"}, {Name: "QDCLen3", Label: "Length 3", Unit: "µs"},
		{Name: "QDCLen4", Label: "Length 4", Unit: "µs"}, {Name: "QDCLen5", Label: "Length 5", Unit: "µs"},
		{Name: "QDCLen6", Label: "Length 6", Unit: "µs"}, {Name: "QDCLen7", Label: "Length 7", Unit: "µs"},
	}, Bits: []Bit{{9, "QDC on", "Write the QDC sums in every event"}}},
	{ID: "traces", Title: "Traces", Parameters: []Parameter{
		{Name: "TRACE_LENGTH", Label: "Length", Unit: "µs"},
		{Name: "TRACE_DELAY", Label: "Delay", Unit: "µs"},
		{Name: "XDT", Label: "Scope step", Unit: "µs"},
	}, Bits: []Bit{
		{8, "Record traces", "Write the trace in every event. This gives much more data"},
		{17, "No trace for large pulses", "Uses the energy cut"},
	}},
	{ID: "coincidence", Title: "Coincidence", Parameters: []Parameter{
		{Name: "FASTTRIGBACKLEN", Label: "Fast trigger length", Unit: "µs"},
		{Name: "ExternDelayLen", Label: "External delay", Unit: "µs"},
		{Name: "ExtTrigStretch", Label: "External trigger stretch", Unit: "µs"},
		{Name: "ChanTrigStretch", Label: "Channel trigger stretch", Unit: "µs"},
		{Name: "FtrigoutDelay", Label: "Fast trigger delay", Unit: "µs"},
		{Name: "VetoStretch", Label: "Veto stretch", Unit: "µs"},
		{Name: "MultiplicityMaskL", Label: "Multiplicity mask L", Hex: true},
		{Name: "MultiplicityMaskH", Label: "Multiplicity mask H", Hex: true},
	}, Bits: []Bit{
		{0, "External fast trigger", "Otherwise the group trigger"},
		{1, "Module gate", "Validate with the module gate. Otherwise the global validation signal"},
		{3, "Channel gate", "Validate with the channel gate. Otherwise the channel validation signal"},
		{4, "Block when full", "Stop taking data when the trace or header memory is full"},
		{6, "Veto", "The veto can stop the channel trigger"},
		{11, "Global validation", "Needs a global trigger"},
		{13, "Channel validation", "Needs a channel trigger"},
		{18, "External group trigger", "Otherwise the local fast trigger"},
		{19, "Channel veto from trigger", "From the channel validation trigger. Otherwise the front panel"},
		{20, "Module veto from trigger", "From the module validation trigger. Otherwise the front panel"},
		{21, "External time", "Write external timestamps in every event"},
	}},
}

var moduleTab = Tab{ID: "module", Title: "Module", Parameters: []Parameter{
	{Name: "SLOW_FILTER_RANGE", Label: "Slow filter range"},
	{Name: "FAST_FILTER_RANGE", Label: "Fast filter range"},
	{Name: "CrateID", Label: "Crate ID"},
	{Name: "FastTrigBackplaneEna", Label: "Backplane fast trigger mask", Hex: true},
	{Name: "TrigConfig0", Label: "TrigConfig0", Hex: true},
	{Name: "TrigConfig1", Label: "TrigConfig1", Hex: true},
	{Name: "TrigConfig2", Label: "TrigConfig2", Hex: true},
	{Name: "TrigConfig3", Label: "TrigConfig3", Hex: true},
}, Bits: []Bit{
	{6, "Run leader (chassis master)", "Starts the runs in all modules. Exactly one module must have this"},
	{0, "Pull-ups", "For the trigger lines on the backplane"},
	{4, "Director", ""},
	{7, "Global fast trigger source", ""},
	{8, "External trigger source", ""},
	{10, "Use the inhibit signal", ""},
	{11, "Several crates", "Share clock and triggers with other crates"},
	{12, "Sort events", "Sort the events of this module by time"},
	{13, "Fast triggers to the backplane", ""},
}}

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
