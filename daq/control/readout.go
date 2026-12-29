package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"
)

// Readout talks to ocldaq-readout. The interface is described in
// daq/readout/http_api.h.
type Readout struct {
	address string
	client  http.Client
}

type Status struct {
	State           string
	Error           string
	Note            string
	Modules         []Module
	SettingsVersion uint64 `json:"settings_version"`
	Directory       string
	DiskFreeBytes   uint64 `json:"disk_free_bytes"`
	Run             struct {
		Name            string
		Comment         string
		Seconds         float64
		Events          uint64
		Bytes           uint64
		EventsPerSecond float64 `json:"events_per_second"`
	}
	LastRun *struct {
		Files    []string
		Warnings []string
	} `json:"last_run"`
}

type Module struct {
	Slot        int
	Crate       int
	Revision    string
	ADCMsps     int `json:"adc_msps"`
	ADCBits     int `json:"adc_bits"`
	Channels    int
	Serial      uint32
	Firmware    uint32
	InputRates  []float64 `json:"input_rates"`
	OutputRates []float64 `json:"output_rates"`

	// The list-mode data on its way from the module.
	BytesPerSecond    float64 `json:"bytes_per_second"`
	WaitingBytes      uint64  `json:"waiting_bytes"`
	HardwareOverflows uint64  `json:"hardware_overflows"`
	DroppedBytes      uint64  `json:"dropped_bytes"`
}

// DataLost tells if data may be missing in this run.
func (m Module) DataLost() bool { return m.HardwareOverflows > 0 || m.DroppedBytes > 0 }

type Settings struct {
	Version uint64           `json:"version"`
	Modules []ModuleSettings `json:"modules"`
}

type ModuleSettings struct {
	Slot       int                  `json:"slot"`
	Parameters map[string]uint32    `json:"parameters,omitempty"`
	Channels   map[string][]float64 `json:"channels,omitempty"`
}

// ParameterChange is a value that the module did not accept as it was.
type ParameterChange struct {
	Slot      int
	Channel   int // -1 for a module parameter
	Name      string
	Requested float64
	Actual    float64
}

type RunSummary struct {
	Name    string
	Comment string
	State   string
	Start   time.Time
	Stop    time.Time
	Error   string
	Events  uint64
	Bytes   uint64

	LateEvents uint64 `json:"late_events"`
	BadWords   uint64 `json:"bad_words"`
}

func NewReadout(address string) *Readout {
	// Long enough to change all parameters, which can take 6 ms per offset.
	return &Readout{strings.TrimSuffix(address, "/"), http.Client{Timeout: 60 * time.Second}}
}

// ErrOffline means that there is no contact with the readout.
var ErrOffline = errors.New("no contact with the readout. Is ocldaq-readout running?")

func (r *Readout) do(ctx context.Context, method, path string, request any) ([]byte, error) {
	var body io.Reader
	if method == http.MethodPost {
		data, err := json.Marshal(request)
		if err != nil {
			return nil, err
		}
		body = bytes.NewReader(data)
	}
	req, err := http.NewRequestWithContext(ctx, method, r.address+path, body)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Content-Type", "application/json")
	response, err := r.client.Do(req)
	if err != nil {
		return nil, ErrOffline
	}
	defer response.Body.Close()
	data, err := io.ReadAll(response.Body)
	if err != nil {
		return nil, ErrOffline
	}
	if response.StatusCode != http.StatusOK {
		var failure struct{ Error string }
		if json.Unmarshal(data, &failure) == nil && failure.Error != "" {
			return nil, errors.New(failure.Error)
		}
		return nil, fmt.Errorf("the readout answered %s", response.Status)
	}
	return data, nil
}

// quick is for requests that do not wait for the modules.
func quick(ctx context.Context) (context.Context, context.CancelFunc) {
	return context.WithTimeout(ctx, 3*time.Second)
}

func (r *Readout) get(ctx context.Context, path string, result any) error {
	ctx, cancel := quick(ctx)
	defer cancel()
	data, err := r.do(ctx, http.MethodGet, path, nil)
	if err != nil {
		return err
	}
	return json.Unmarshal(data, result)
}

func (r *Readout) Status(ctx context.Context) (status Status, err error) {
	err = r.get(ctx, "/api/status", &status)
	return
}

func (r *Readout) Runs(ctx context.Context) ([]RunSummary, error) {
	var raw []struct {
		RunSummary
		Start, Stop string // empty if missing
	}
	if err := r.get(ctx, "/api/runs", &raw); err != nil {
		return nil, err
	}
	runs := make([]RunSummary, len(raw))
	for i, run := range raw {
		runs[i] = run.RunSummary
		runs[i].Start, _ = time.Parse(time.RFC3339, run.Start)
		runs[i].Stop, _ = time.Parse(time.RFC3339, run.Stop)
	}
	return runs, nil
}

func (r *Readout) Settings(ctx context.Context) (settings Settings, err error) {
	err = r.get(ctx, "/api/settings", &settings)
	return
}

// RunFile gives the YAML file of a run, with its results and settings.
func (r *Readout) RunFile(ctx context.Context, name string) ([]byte, error) {
	ctx, cancel := quick(ctx)
	defer cancel()
	return r.do(ctx, http.MethodGet, "/api/run.yml?name="+url.QueryEscape(name), nil)
}

// SettingsFile gives the settings as the text of a settings file.
func (r *Readout) SettingsFile(ctx context.Context) (string, error) {
	ctx, cancel := quick(ctx)
	defer cancel()
	data, err := r.do(ctx, http.MethodGet, "/api/settings.yml", nil)
	return string(data), err
}

// Scope gives a measurement as JSON. It can take several seconds.
func (r *Readout) Scope(ctx context.Context, what string, query url.Values) ([]byte, error) {
	return r.do(ctx, http.MethodGet, "/api/scope/"+what+"?"+query.Encode(), nil)
}

// StartHistograms lets one module fill its energy histograms.
func (r *Readout) StartHistograms(ctx context.Context, slot int) error {
	_, err := r.do(ctx, http.MethodPost, "/api/scope/energy/start", map[string]int{"slot": slot})
	return err
}

func (r *Readout) StopHistograms(ctx context.Context) error {
	_, err := r.do(ctx, http.MethodPost, "/api/scope/energy/stop", struct{}{})
	return err
}

func (r *Readout) AdjustOffsets(ctx context.Context, slot int) error {
	_, err := r.do(ctx, http.MethodPost, "/api/scope/offsets", map[string]int{"slot": slot})
	return err
}

func (r *Readout) FindBaselineCut(ctx context.Context, slot, channel int) error {
	_, err := r.do(ctx, http.MethodPost, "/api/scope/baseline-cut", map[string]int{"slot": slot, "channel": channel})
	return err
}

func (r *Readout) apply(ctx context.Context, request any) ([]ParameterChange, error) {
	data, err := r.do(ctx, http.MethodPost, "/api/settings", request)
	if err != nil {
		return nil, err
	}
	var result struct{ Changes []ParameterChange }
	err = json.Unmarshal(data, &result)
	return result.Changes, err
}

// Apply writes the parameters in settings, if they are still that version.
func (r *Readout) Apply(ctx context.Context, settings Settings) ([]ParameterChange, error) {
	return r.apply(ctx, settings)
}

func (r *Readout) ApplyFile(ctx context.Context, yaml string) ([]ParameterChange, error) {
	return r.apply(ctx, map[string]string{"yaml": yaml})
}

// Boot starts to boot the modules. An empty file means default settings.
func (r *Readout) Boot(ctx context.Context, yaml string) error {
	request := map[string]string{}
	if yaml != "" {
		request["yaml"] = yaml
	}
	_, err := r.do(ctx, http.MethodPost, "/api/boot", request)
	return err
}

// StartRun starts a run. Zero seconds means until it is stopped.
func (r *Readout) StartRun(ctx context.Context, name, comment string, seconds float64) error {
	request := map[string]any{"name": name, "comment": comment}
	if seconds != 0 {
		request["seconds"] = seconds
	}
	_, err := r.do(ctx, http.MethodPost, "/api/run/start", request)
	return err
}

func (r *Readout) StopRun(ctx context.Context) error {
	_, err := r.do(ctx, http.MethodPost, "/api/run/stop", struct{}{})
	return err
}
