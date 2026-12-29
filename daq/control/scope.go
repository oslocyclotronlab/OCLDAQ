package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/url"
	"slices"
	"strconv"
)

// ScopeKind is one of the views of the scope. ID is also the name of the
// measurement in the readout (/api/scope/...).
type ScopeKind struct{ ID, Title, Hint string }

var scopeKinds = []ScopeKind{
	{"adc", "ADC", "Samples straight from the ADC, without a trigger."},
	{"event", "Events", "Traces from the data of the present run, one of many. These have the full time resolution."},
	{"energy", "Energies", "The energies found by the module, from the histogram in its memory."},
	{"baselines", "Baselines", "Baselines of the energy filter, between pulses. According to XIA, the baseline cut should be 0 while they are measured."},
}

// filterParameters are used in the analysis of a trace (static/analysis.js).
var filterParameters = []Parameter{
	{Name: "TRIGGER_RISETIME", Label: "Trigger rise time", Unit: "µs"},
	{Name: "TRIGGER_FLATTOP", Label: "Trigger flat top", Unit: "µs"},
	{Name: "TRIGGER_THRESHOLD", Label: "Trigger threshold", Unit: "ADC units"},
	{Name: "CFDDelay", Label: "CFD delay", Unit: "µs"},
	{Name: "CFDScale", Label: "CFD scale", Unit: "0–7"},
	{Name: "ENERGY_RISETIME", Label: "Energy rise time", Unit: "µs"},
	{Name: "ENERGY_FLATTOP", Label: "Energy flat top", Unit: "µs"},
	{Name: "TAU", Label: "Decay time", Unit: "µs"},
}

type scopeData struct {
	Kind       ScopeKind
	Kinds      []ScopeKind
	Module     Module
	Modules    []Module
	Channel    int
	All        bool // show all channels; Channel is then 0
	Channels   []int
	Maximum    int // of the ADC
	Settings   ModuleSettings
	Version    uint64
	Filters    []Parameter
	Problem    string // why there is nothing to see with the present settings
	ProblemTab string // the page where that can be changed
}

func (d scopeData) IsTrace() bool { return d.Kind.ID == "adc" || d.Kind.ID == "event" }

func (d scopeData) ChannelName() string {
	if d.All {
		return "all"
	}
	return strconv.Itoa(d.Channel)
}

func (d scopeData) value(p Parameter) string {
	if values := d.Settings.Channels[p.Name]; d.Channel < len(values) {
		return p.Text(values[d.Channel])
	}
	return ""
}

func (d scopeData) BaselineCut() string { return d.value(Parameter{Name: "BLCUT"}) }

func (d scopeData) hasBit(bit int) bool {
	values := d.Settings.Channels[channelBits]
	return d.Channel < len(values) && uint32(values[d.Channel])&(1<<bit) != 0
}

func (a *App) firstScopePage(w http.ResponseWriter, r *http.Request) {
	status := a.status(r.Context())
	if len(status.Modules) == 0 {
		a.message(w, r, http.StatusOK, "Scope", "The scope can be used when the modules have been booted.")
		return
	}
	kind := "adc"
	switch status.State {
	case "running":
		kind = "event"
	case "measuring":
		kind = "energy"
	}
	http.Redirect(w, r, fmt.Sprintf("/scope/%d/0/%s", status.Modules[0].Slot, kind), http.StatusSeeOther)
}

// findChannel gives the module, channel and kind in the address. The channel
// "all" gives 0 and true.
func findChannel(r *http.Request, modules []Module) (module Module, channel int, all bool, kind ScopeKind, found bool) {
	slot, _ := strconv.Atoi(r.PathValue("slot"))
	channel, err := strconv.Atoi(r.PathValue("channel"))
	k := slices.IndexFunc(scopeKinds, func(k ScopeKind) bool { return k.ID == r.PathValue("kind") })
	index := slices.IndexFunc(modules, func(m Module) bool { return m.Slot == slot })
	if k < 0 || index < 0 {
		return
	}
	module, kind = modules[index], scopeKinds[k]
	if r.PathValue("channel") == "all" {
		return module, 0, true, kind, kind.ID != "event"
	}
	return module, channel, false, kind, err == nil && channel >= 0 && channel < module.Channels
}

const noSuchChannel = "There is no such channel, or the modules have not been booted."

func (a *App) scopePage(w http.ResponseWriter, r *http.Request) {
	status := a.status(r.Context())
	module, channel, all, kind, found := findChannel(r, status.Modules)
	if !found {
		a.message(w, r, http.StatusNotFound, "Scope", noSuchChannel)
		return
	}
	data := scopeData{Kind: kind, Kinds: scopeKinds, Module: module, Modules: status.Modules, Channel: channel, All: all,
		Maximum: 1<<module.ADCBits - 1, Filters: filterParameters}
	for c := range module.Channels {
		data.Channels = append(data.Channels, c)
	}
	settings, err := a.readout.Settings(r.Context())
	if err != nil {
		a.message(w, r, http.StatusBadGateway, "Scope", sentence(err))
		return
	}
	data.Version = settings.Version
	for _, m := range settings.Modules {
		if m.Slot == module.Slot {
			data.Settings = m
		}
	}
	switch {
	case all:
	case kind.ID == "event" && !data.hasBit(8):
		data.Problem, data.ProblemTab = "This channel does not record traces, so there will be nothing to see. Turn on “Traces” before a run.", "channel"
	case kind.ID == "energy" && !data.hasBit(7):
		data.Problem, data.ProblemTab = "“Histogram” is off for this channel. According to XIA's manual the modules ignore this, but if there is nothing to see, turn it on.", "channel"
	}
	a.render(w, r, http.StatusOK, "scope", Page{Title: fmt.Sprintf("Scope: slot %d channel %s", module.Slot, data.ChannelName()), Status: status, Data: data})
}

// scopeMeasure passes on the measurement as it is. scope.js draws it.
func (a *App) scopeMeasure(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	fail := func(code int, err error) {
		w.WriteHeader(code)
		_ = json.NewEncoder(w).Encode(map[string]string{"error": sentence(err)})
	}
	status, err := a.readout.Status(r.Context())
	if err != nil {
		fail(http.StatusBadGateway, err)
		return
	}
	module, channel, all, kind, found := findChannel(r, status.Modules)
	if !found {
		fail(http.StatusNotFound, errors.New(noSuchChannel))
		return
	}
	query := url.Values{"slot": {strconv.Itoa(module.Slot)}}
	what := kind.ID
	if all {
		what = "overview"
		query.Set("kind", kind.ID)
	} else {
		query.Set("channel", strconv.Itoa(channel))
		if r.URL.Query().Get("pulse") == "1" {
			query.Set("pulse", "1")
		}
	}
	data, err := a.readout.Scope(r.Context(), what, query)
	if err != nil {
		fail(http.StatusConflict, err)
		return
	}
	_, _ = w.Write(data)
}

// scopeAction does what the buttons on the page ask for.
func (a *App) scopeAction(w http.ResponseWriter, r *http.Request) {
	status := a.status(r.Context())
	module, channel, all, kind, found := findChannel(r, status.Modules)
	if !found {
		a.message(w, r, http.StatusNotFound, "Scope", noSuchChannel)
		return
	}
	name := strconv.Itoa(channel)
	if all {
		name = "all"
	}
	back := fmt.Sprintf("/scope/%d/%s/%s", module.Slot, name, kind.ID)
	switch action := r.PathValue("action"); {
	case action == "start":
		done(w, r, back, a.readout.StartHistograms(r.Context(), module.Slot), "")
	case action == "stop":
		done(w, r, back, a.readout.StopHistograms(r.Context()), "")
	case action == "offsets":
		a.tune(w, r, back, fmt.Sprintf("Adjusted offsets, slot %d", module.Slot), "The offsets have been adjusted.",
			func(ctx context.Context) ([]ParameterChange, error) {
				return nil, a.readout.AdjustOffsets(ctx, module.Slot)
			})
	case action == "baseline-cut" && !all:
		a.tune(w, r, back, fmt.Sprintf("Found baseline cut, slot %d channel %d", module.Slot, channel), "The baseline cut has been found.",
			func(ctx context.Context) ([]ParameterChange, error) {
				return nil, a.readout.FindBaselineCut(ctx, module.Slot, channel)
			})
	case action == "filters" && !all:
		a.tune(w, r, back, fmt.Sprintf("Filters from the scope, slot %d channel %d", module.Slot, channel), "The filters are in use.",
			func(ctx context.Context) ([]ParameterChange, error) {
				return a.applyFilters(ctx, r, module.Slot, channel)
			})
	default:
		a.message(w, r, http.StatusNotFound, "Scope", "There is no such action.")
	}
}

var errNothingToChange = errors.New("there was nothing to change")

func (a *App) applyFilters(ctx context.Context, r *http.Request, slot, channel int) ([]ParameterChange, error) {
	settings, err := a.readout.Settings(ctx)
	if err != nil {
		return nil, err
	}
	if r.FormValue("version") != strconv.FormatUint(settings.Version, 10) {
		return nil, errors.New("nothing was changed, because the settings have been changed by someone else in the meantime")
	}
	index := slices.IndexFunc(settings.Modules, func(m ModuleSettings) bool { return m.Slot == slot })
	if index < 0 {
		return nil, errors.New("there are no settings for this module")
	}
	changes := ModuleSettings{Slot: slot, Channels: map[string][]float64{}}
	for _, p := range filterParameters {
		old := settings.Modules[index].Channels[p.Name]
		if channel >= len(old) {
			return nil, fmt.Errorf("%s is missing in the settings", p.Name)
		}
		value, err := p.newValue(r.Form, channel, old[channel])
		if err != nil {
			return nil, err
		}
		if value != old[channel] {
			values := slices.Clone(old) // the other channels keep their values
			values[channel] = value
			changes.Channels[p.Name] = values
		}
	}
	if len(changes.Channels) == 0 {
		return nil, errNothingToChange
	}
	return a.readout.Apply(ctx, Settings{Version: settings.Version, Modules: []ModuleSettings{changes}})
}

// tune changes settings, and saves them in the history before and after.
func (a *App) tune(w http.ResponseWriter, r *http.Request, back, comment, success string,
	change func(context.Context) ([]ParameterChange, error)) {
	a.history.Lock()
	defer a.history.Unlock()
	err := a.save(r.Context(), commentAsRead)
	var rounded []ParameterChange
	if err == nil {
		rounded, err = change(r.Context())
	}
	if errors.Is(err, errNothingToChange) {
		done(w, r, back, nil, sentence(err))
		return
	}
	if err != nil {
		done(w, r, back, err, "")
		return
	}
	if err := a.save(r.Context(), comment); err != nil {
		done(w, r, back, fmt.Errorf("the settings are in use, but could not be saved: %w", err), "")
		return
	}
	if len(rounded) > 0 {
		setFlash(w, Alert{"warn", "In use, but the module cannot have exactly these values: " + describe(rounded) + "."})
		http.Redirect(w, r, back, http.StatusSeeOther)
		return
	}
	done(w, r, back, nil, success)
}
