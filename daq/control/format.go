package main

import (
	"fmt"
	"html/template"
	"net/url"
	"strconv"
	"strings"
	"time"
)

// Functions for the templates.
var templateFunctions = template.FuncMap{
	"count":     formatCount,
	"bytes":     formatBytes,
	"megabytes": func(n float64) float64 { return n / 1e6 },
	"rate":      formatRate,
	"duration":  formatDuration,
	"localTime": func(t time.Time) string { return t.Local().Format("2 Jan 2006 15:04:05") },
	"at":        valueAt,
	"rows":      func(modules []Module) []int { return make([]int, maxChannels(modules)) },
	"value":     func(d settingsData, p Parameter, channel int) string { return d.value(p, channel) },
	"ticked":    func(d settingsData, bit, channel int) bool { return d.ticked(bit, channel) },
	"pileUp":    func(d settingsData, channel int) int { return d.pileUp(channel) },
	"choices":   func() []string { return pileUpChoices },
	"pField":    parameterField,
	"bField":    bitField,
	"puField":   pileUpField,
	"limits":    func(d settingsData, p Parameter) string { return p.Range(d.Module) },
	"filterRanges": func(d settingsData) []FilterRange {
		return filterRanges(d.Module, d.Settings.Parameters["SLOW_FILTER_RANGE"])
	},
	"hasPrefix":   strings.HasPrefix,
	"filterValue": func(d scopeData, p Parameter) string { return d.value(p) },
}

// formatCount writes 1234567 as 1 234 567.
func formatCount(n uint64) string {
	text := strconv.FormatUint(n, 10)
	for i := len(text) - 3; i > 0; i -= 3 {
		text = text[:i] + "\u202f" + text[i:]
	}
	return text
}

func formatBytes(n uint64) string {
	value := float64(n)
	for _, unit := range []string{"B", "kB", "MB", "GB"} {
		if value < 1000 {
			if unit == "B" {
				return fmt.Sprintf("%.0f B", value)
			}
			return fmt.Sprintf("%.1f %s", value, unit)
		}
		value /= 1000
	}
	return fmt.Sprintf("%.2f TB", value)
}

func formatRate(value float64) string {
	switch {
	case value == 0:
		return "0"
	case value < 100:
		return fmt.Sprintf("%.1f", value)
	default:
		return formatCount(uint64(value + 0.5))
	}
}

func formatDuration(seconds float64) string {
	s := int(seconds)
	return fmt.Sprintf("%d:%02d:%02d", s/3600, s/60%60, s%60)
}

// valueAt gives nil if there is no such channel, or no rate yet.
func valueAt(values []float64, index int) any {
	if index < len(values) {
		return values[index]
	}
	return nil
}

func maxChannels(modules []Module) int {
	n := 0
	for _, module := range modules {
		n = max(n, module.Channels)
	}
	return n
}

// The three below give what to show in the form: what the user sent if that was
// refused, and otherwise the value in the module.

func (d settingsData) value(p Parameter, channel int) string {
	if d.Form != nil {
		return d.Form.Get(parameterField(p.Name, channel))
	}
	if d.Tab.ID == moduleTab.ID {
		return p.Text(float64(d.Settings.Parameters[p.Name]))
	}
	if values := d.Settings.Channels[p.Name]; channel < len(values) {
		return p.Text(values[channel])
	}
	return ""
}

func (d settingsData) mask(channel int) uint32 {
	if d.Tab.ID == moduleTab.ID {
		return d.Settings.Parameters[moduleBits]
	}
	if values := d.Settings.Channels[channelBits]; channel < len(values) {
		return uint32(values[channel])
	}
	return 0
}

func (d settingsData) ticked(bit, channel int) bool {
	if d.Form != nil {
		return d.Form.Has(bitField(bit, channel))
	}
	return d.mask(channel)&(1<<bit) != 0
}

func (d settingsData) pileUp(channel int) int {
	if d.Form != nil {
		return parseChoice(d.Form, channel)
	}
	return int(d.mask(channel) >> pileUpShift & 3)
}

func parseChoice(form url.Values, channel int) int {
	choice, _ := strconv.Atoi(form.Get(pileUpField(channel)))
	return choice
}
