package main

import (
	"bufio"
	"cmp"
	"context"
	"encoding/csv"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"math"
	"mime"
	"net/http"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Rates remembers the count rates and data rates of all runs, for graphs. There
// is a value for every second in the last hours, and averages over 10 s for the
// last week. The averages are also in files, one per day, so that they are still
// there when this program is started again.
type Rates struct {
	folder string

	mu        sync.Mutex
	newest    []RateSample // one per second
	averages  []RateSample // one per averageTime
	adding    []RateSample // seconds that are not in an average yet
	detectors []Detector
}

const (
	averageTime  = 10 * time.Second
	keepNewest   = 2 * time.Hour
	keepAverages = 7 * 24 * time.Hour
)

// RateSample has the rates in the time before Time.
type RateSample struct {
	Time    time.Time  `json:"time"`
	Run     string     `json:"run"`
	Modules []SlotRate `json:"modules"`
}

type SlotRate struct {
	Crate  int       `json:"crate"`
	Slot   int       `json:"slot"` // only one module has this number
	Input  []float32 `json:"in"`   // triggers per second in each channel
	Output []float32 `json:"out"`  // events per second
	Bytes  float32   `json:"bytes"`
}

// Detector is a line in the calibration file of ocldaq-online.
type Detector struct {
	Crate   int    `json:"crate"`
	Slot    int    `json:"slot"`
	Channel int    `json:"channel"`
	Type    string `json:"type"`
	ID      int    `json:"id"`
}

func OpenRates(folder string) (*Rates, error) {
	if err := os.MkdirAll(folder, 0o755); err != nil {
		return nil, err
	}
	r := &Rates{folder: folder}
	if data, err := os.ReadFile(r.detectorFile()); err == nil {
		if err := json.Unmarshal(data, &r.detectors); err != nil {
			log.Printf("%s: %v", r.detectorFile(), err)
		}
	}
	files, err := filepath.Glob(filepath.Join(folder, "????-??-??.jsonl"))
	if err != nil {
		return nil, err
	}
	oldest := time.Now().Add(-keepAverages)
	for _, path := range files { // sorted, so the oldest is first
		if strings.TrimSuffix(filepath.Base(path), ".jsonl") < oldest.UTC().Format(time.DateOnly) {
			continue
		}
		if err := r.load(path, oldest); err != nil {
			return nil, err
		}
	}
	return r, nil
}

func (r *Rates) detectorFile() string { return filepath.Join(r.folder, "detectors.json") }

func (r *Rates) load(path string, oldest time.Time) error {
	file, err := os.Open(path)
	if err != nil {
		return err
	}
	defer file.Close()
	lines := bufio.NewScanner(file)
	lines.Buffer(nil, 1<<20)
	for lines.Scan() {
		var sample RateSample
		// The last line can be half written, if the computer lost its power.
		if json.Unmarshal(lines.Bytes(), &sample) == nil && sample.Time.After(oldest) {
			r.averages = append(r.averages, sample)
		}
	}
	return lines.Err()
}

// Add takes a sample that was just measured.
func (r *Rates) Add(sample RateSample) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	var done *RateSample
	if len(r.adding) > 0 && (r.adding[0].Run != sample.Run ||
		!r.adding[0].Time.Truncate(averageTime).Equal(sample.Time.Truncate(averageTime))) {
		done = r.average()
	}
	r.adding = append(r.adding, sample)
	r.newest = append(dropBefore(r.newest, sample.Time.Add(-keepNewest)), sample)
	return r.keep(done)
}

// Finish is for the last seconds of a run.
func (r *Rates) Finish() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.keep(r.average())
}

// average empties r.adding. The mutex must be locked for these two.
func (r *Rates) average() *RateSample {
	if len(r.adding) == 0 {
		return nil
	}
	last := r.adding[len(r.adding)-1]
	mean := RateSample{Time: last.Time, Run: last.Run}
	for _, module := range last.Modules {
		sum := SlotRate{Crate: module.Crate, Slot: module.Slot, Input: make([]float32, len(module.Input)), Output: make([]float32, len(module.Output))}
		count := float32(0)
		for _, sample := range r.adding {
			for _, m := range sample.Modules {
				if m.Slot != module.Slot || len(m.Input) != len(sum.Input) || len(m.Output) != len(sum.Output) {
					continue
				}
				count++
				sum.Bytes += m.Bytes
				for i := range m.Input {
					sum.Input[i] += m.Input[i]
				}
				for i := range m.Output {
					sum.Output[i] += m.Output[i]
				}
			}
		}
		round := func(value float32) float32 { // short numbers in the file
			return float32(math.Round(float64(value/count)*100) / 100)
		}
		sum.Bytes = float32(math.Round(float64(sum.Bytes / count)))
		for i := range sum.Input {
			sum.Input[i] = round(sum.Input[i])
		}
		for i := range sum.Output {
			sum.Output[i] = round(sum.Output[i])
		}
		mean.Modules = append(mean.Modules, sum)
	}
	r.adding = r.adding[:0]
	return &mean
}

func (r *Rates) keep(average *RateSample) error {
	if average == nil {
		return nil
	}
	r.averages = append(dropBefore(r.averages, average.Time.Add(-keepAverages)), *average)
	line, err := json.Marshal(average)
	if err != nil {
		return err
	}
	path := filepath.Join(r.folder, average.Time.UTC().Format(time.DateOnly)+".jsonl")
	file, err := os.OpenFile(path, os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o644)
	if err != nil {
		return err
	}
	// The line break comes first, as the last line can be half written.
	_, err = file.Write(append([]byte{'\n'}, line...))
	return errors.Join(err, file.Close())
}

func dropBefore(samples []RateSample, oldest time.Time) []RateSample {
	first, _ := slices.BinarySearchFunc(samples, oldest, func(s RateSample, t time.Time) int { return s.Time.Compare(t) })
	return samples[first:]
}

// SetDetectors also saves them, for when ocldaq-online is not running.
func (r *Rates) SetDetectors(detectors []Detector) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if slices.Equal(detectors, r.detectors) {
		return nil
	}
	r.detectors = detectors
	data, err := json.Marshal(detectors)
	if err != nil {
		return err
	}
	return os.WriteFile(r.detectorFile(), data, 0o644)
}

func (r *Rates) Detectors() []Detector {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.detectors // never changed, only replaced
}

// between copies the samples in a time, from the most detailed list that goes
// back far enough. averaged tells if there are averages among them.
func (r *Rates) between(from, to time.Time) (samples []RateSample, averaged bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	list, averaged := r.averages, true
	if to.Sub(from) <= keepNewest && len(r.newest) > 0 && (!r.newest[0].Time.After(from) ||
		len(r.averages) == 0 || !r.averages[0].Time.Before(r.newest[0].Time)) {
		list, averaged = r.newest, false
	} else if n := len(r.newest); n > 0 {
		// The seconds after the last average.
		end := time.Time{}
		if len(list) > 0 {
			end = list[len(list)-1].Time
		}
		list = slices.Concat(list, dropBefore(r.newest, end.Add(time.Nanosecond)))
	}
	list = dropBefore(list, from)
	last, _ := slices.BinarySearchFunc(list, to, func(s RateSample, t time.Time) int {
		if s.Time.After(t) {
			return 1
		}
		return -1
	})
	return slices.Clone(list[:last]), averaged
}

// --- graphs ---

// RateSeries is one line in a graph.
type RateSeries struct {
	Name     string     `json:"name"`
	Channels []string   `json:"channels"` // where the detector is connected
	Newest   *float64   `json:"newest"`   // null if no run is active
	Silent   int        `json:"silent"`   // detectors without counts now; see silentTime
	Values   []*float64 `json:"values"`   // null if there was no run
}

type RateGraphs struct {
	Times  []float64    `json:"times"` // seconds since 1970, in the middle of each step
	Step   float64      `json:"step"`
	Runs   []RateRun    `json:"runs"`
	Series []RateSeries `json:"series"`
}

type RateRun struct {
	Name string  `json:"name"`
	From float64 `json:"from"`
}

type channelKey struct{ slot, channel int }

// rateGroup is what is added up in one series.
type rateGroup struct {
	name     string
	channels []channelKey
	bytes    []int // slots, if it is a data rate
	named    bool  // in the calibration file, so there should be counts
}

// silentTime is how long there must be no counts at all, as some detectors have
// less than one per second.
const silentTime = 10 * time.Second

// silent counts the channels without any pulse in the last seconds.
func (g rateGroup) silent(samples []RateSample, to time.Time) (count int) {
	if !g.named || len(samples) == 0 || to.Sub(samples[len(samples)-1].Time) > 5*time.Second {
		return 0 // no run now
	}
	last := samples[len(samples)-1]
	recent := dropBefore(samples, last.Time.Add(-silentTime))
	if recent[0].Run != last.Run || last.Time.Sub(recent[0].Time) < silentTime-2*time.Second {
		return 0 // the run has just started
	}
	for _, key := range g.channels {
		sum := 0.0
		for _, sample := range recent {
			value, _ := rateGroup{channels: []channelKey{key}}.value(sample, false)
			sum += value
		}
		if sum == 0 {
			count++
		}
	}
	return count
}

const (
	dataRates = "data"
	inUnknown = "Slot " // for channels that are not in the calibration file
)

// typeNames puts the detector types in the order of the calibration file.
func typeNames(detectors []Detector) (names []string) {
	for _, d := range detectors {
		if !slices.Contains(names, d.Type) {
			names = append(names, d.Type)
		}
	}
	return
}

// rateGroups gives the series. What is one of:
//
//	""         one series per detector type, and per slot for channels without a name
//	"data"     the data from each module
//	"labr"     one series per detector of a type
//	"Slot 5"   one per channel without a name in this slot
func rateGroups(what string, samples []RateSample, detectors []Detector) (groups []rateGroup) {
	channels, crates := map[int]int{}, map[int]int{} // of each slot
	for _, sample := range samples {
		for _, module := range sample.Modules {
			channels[module.Slot] = max(channels[module.Slot], len(module.Input))
			crates[module.Slot] = module.Crate
		}
	}
	slots := make([]int, 0, len(channels))
	for slot := range channels {
		slots = append(slots, slot)
	}
	slices.Sort(slots)
	if what == dataRates {
		for _, slot := range slots {
			groups = append(groups, rateGroup{name: inUnknown + strconv.Itoa(slot), bytes: []int{slot}})
		}
		return
	}

	named := map[channelKey]bool{}
	add := func(name string, key channelKey, isNamed bool) {
		i := slices.IndexFunc(groups, func(g rateGroup) bool { return g.name == name })
		if i < 0 {
			i = len(groups)
			groups = append(groups, rateGroup{name: name, named: isNamed})
		}
		groups[i].channels = append(groups[i].channels, key)
	}
	ordered := slices.Clone(detectors)
	types := typeNames(detectors)
	slices.SortStableFunc(ordered, func(a, b Detector) int {
		return cmp.Or(cmp.Compare(slices.Index(types, a.Type), slices.Index(types, b.Type)), cmp.Compare(a.ID, b.ID))
	})
	for _, d := range ordered {
		key := channelKey{d.Slot, d.Channel}
		if d.Crate != crates[d.Slot] || d.Channel >= channels[d.Slot] || named[key] {
			continue
		}
		named[key] = true
		if what == "" {
			add(d.Type, key, true)
		} else if what == d.Type {
			add(d.Type+" "+strconv.Itoa(d.ID), key, true)
		}
	}
	for _, slot := range slots {
		name := inUnknown + strconv.Itoa(slot)
		for channel := range channels[slot] {
			key := channelKey{slot, channel}
			if named[key] {
				continue
			}
			if what == "" {
				add(name, key, false)
			} else if what == name {
				add(name+" channel "+strconv.Itoa(channel), key, false)
			}
		}
	}
	return
}

func (g rateGroup) value(sample RateSample, output bool) (sum float64, found bool) {
	for _, module := range sample.Modules {
		if slices.Contains(g.bytes, module.Slot) {
			sum, found = sum+float64(module.Bytes), true
		}
		list := module.Input
		if output {
			list = module.Output
		}
		for _, key := range g.channels {
			if key.slot == module.Slot && key.channel < len(list) {
				sum, found = sum+float64(list[key.channel]), true
			}
		}
	}
	return
}

// maximumSteps is about what can be seen in a graph.
const maximumSteps = 400

// graphs averages the samples in steps of the same length.
func graphs(samples []RateSample, averaged bool, detectors []Detector, what string, output bool, from, to time.Time) RateGraphs {
	step := time.Second
	for _, s := range []int{2, 5, 10, 20, 30, 60, 120, 300, 600, 1200, 1800, 3600} {
		if to.Sub(from) <= maximumSteps*step {
			break
		}
		step = time.Duration(s) * time.Second
	}
	if averaged {
		step = max(step, averageTime) // or there are gaps
	} else {
		step = max(step, 2*time.Second) // as the samples are not exactly 1 s apart
	}
	first := from.Truncate(step)
	count := int(to.Sub(first)/step) + 1
	result := RateGraphs{Step: step.Seconds(), Runs: []RateRun{}, Series: []RateSeries{}, Times: make([]float64, count)}
	for i := range result.Times {
		result.Times[i] = float64(first.UnixMilli())/1000 + (float64(i)+0.5)*step.Seconds()
	}
	run := ""
	for _, sample := range samples {
		if sample.Run != run {
			run = sample.Run
			result.Runs = append(result.Runs, RateRun{run, float64(sample.Time.UnixMilli()) / 1000})
		}
	}
	for _, group := range rateGroups(what, samples, detectors) {
		series := RateSeries{Name: group.name, Channels: []string{}, Silent: group.silent(samples, to), Values: make([]*float64, count)}
		for _, key := range group.channels {
			series.Channels = append(series.Channels, fmt.Sprintf("slot %d channel %d", key.slot, key.channel))
		}
		sums, numbers := make([]float64, count), make([]float64, count)
		for _, sample := range samples {
			i := int(sample.Time.Sub(first) / step)
			if value, found := group.value(sample, output); found && i >= 0 && i < count {
				sums[i] += value
				numbers[i]++
				if to.Sub(sample.Time) < 5*time.Second {
					series.Newest = &value
				}
			}
		}
		for i := range sums {
			if numbers[i] > 0 {
				mean := math.Round(sums[i]/numbers[i]*100) / 100
				series.Values[i] = &mean
			}
		}
		result.Series = append(result.Series, series)
	}
	return result
}

// --- measuring ---

// WatchRates remembers the rates of every second of all runs.
func (a *App) WatchRates(ctx context.Context) {
	run, seconds := "", 0.0
	var asked time.Time
	for {
		status, err := a.readout.Status(ctx)
		if err == nil && status.State == "running" {
			// The readout measures once per second. This can come at any time.
			if status.Run.Name != run || status.Run.Seconds != seconds {
				run, seconds = status.Run.Name, status.Run.Seconds
				if sample := newRateSample(status); len(sample.Modules) > 0 {
					if err := a.rates.Add(sample); err != nil {
						log.Print("Rates: ", err)
					}
				}
			}
		} else if err == nil && run != "" {
			if err := a.rates.Finish(); err != nil {
				log.Print("Rates: ", err)
			}
			run = ""
		}
		if time.Since(asked) > 10*time.Second { // the file can be changed at any time
			asked = time.Now()
			var detectors []Detector
			if a.online.get(ctx, "/api/detectors", &detectors) == nil {
				if err := a.rates.SetDetectors(detectors); err != nil {
					log.Print("Rates: ", err)
				}
			}
		}
		select {
		case <-ctx.Done():
			if err := a.rates.Finish(); err != nil {
				log.Print("Rates: ", err)
			}
			return
		case <-time.After(500 * time.Millisecond):
		}
	}
}

func newRateSample(status Status) RateSample {
	sample := RateSample{Time: time.Now().Round(time.Millisecond), Run: status.Run.Name}
	short := func(values []float64) []float32 {
		list := make([]float32, len(values))
		for i, value := range values {
			list[i] = float32(value)
		}
		return list
	}
	for _, m := range status.Modules {
		if len(m.InputRates) > 0 { // there are none in the first two seconds
			sample.Modules = append(sample.Modules, SlotRate{m.Crate, m.Slot, short(m.InputRates), short(m.OutputRates), float32(m.BytesPerSecond)})
		}
	}
	return sample
}

// --- pages ---

type rateTime struct {
	ID, Title string
	Length    time.Duration
}

var rateTimes = []rateTime{
	{"10m", "10 min", 10 * time.Minute}, {"1h", "1 hour", time.Hour}, {"6h", "6 hours", 6 * time.Hour},
	{"24h", "24 hours", 24 * time.Hour}, {"7d", "7 days", keepAverages}}

type ratesPage struct {
	Show   string // see rateGroups
	Time   string
	Output bool
	Times  []rateTime
	Types  []string
	Named  bool // if there are detector names
	Online string
}

func (p ratesPage) IsData() bool { return p.Show == dataRates }

func readRatesPage(r *http.Request) (ratesPage, time.Duration) {
	query := r.URL.Query()
	page := ratesPage{Show: query.Get("show"), Output: query.Get("rate") == "out", Times: rateTimes}
	i := max(0, slices.IndexFunc(rateTimes, func(t rateTime) bool { return t.ID == query.Get("time") }))
	page.Time = rateTimes[i].ID
	return page, rateTimes[i].Length
}

func (a *App) ratesPage(w http.ResponseWriter, r *http.Request) {
	page, length := readRatesPage(r)
	now := time.Now()
	detectors := a.rates.Detectors()
	page.Named = len(detectors) > 0
	samples, _ := a.rates.between(now.Add(-length), now)
	for _, group := range rateGroups("", samples, detectors) {
		page.Types = append(page.Types, group.name)
	}
	if page.Show != "" && !page.IsData() && !slices.Contains(page.Types, page.Show) {
		page.Types = append(page.Types, page.Show) // from a bookmark; there can be data later
	}
	a.render(w, r, http.StatusOK, "rates", Page{Title: "Rates", Status: a.status(r.Context()), Data: page})
}

func (a *App) ratesData(w http.ResponseWriter, r *http.Request) {
	page, length := readRatesPage(r)
	now := time.Now()
	from := now.Add(-length)
	samples, averaged := a.rates.between(from, now)
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(graphs(samples, averaged, a.rates.Detectors(), page.Show, page.Output, from, now))
}

// ratesFile gives what the graphs show, but with all samples, for other programs.
func (a *App) ratesFile(w http.ResponseWriter, r *http.Request) {
	page, length := readRatesPage(r)
	now := time.Now()
	samples, _ := a.rates.between(now.Add(-length), now)
	groups := rateGroups(page.Show, samples, a.rates.Detectors())
	name := "rates-" + strings.ReplaceAll(cmp.Or(page.Show, "all"), " ", "-") + now.Format("-20060102-150405.csv")
	w.Header().Set("Content-Type", "text/csv")
	w.Header().Set("Content-Disposition", mime.FormatMediaType("attachment", map[string]string{"filename": name}))
	out := csv.NewWriter(w)
	line := []string{"time", "run"}
	for _, group := range groups {
		line = append(line, group.name)
	}
	_ = out.Write(line)
	for _, sample := range samples {
		line = append(line[:0], sample.Time.UTC().Format("2006-01-02T15:04:05.000Z"), sample.Run)
		for _, group := range groups {
			text := ""
			if value, found := group.value(sample, page.Output); found {
				text = strconv.FormatFloat(value, 'f', 2, 64)
			}
			line = append(line, text)
		}
		_ = out.Write(line)
	}
	out.Flush()
}

func (a *App) rateModules(w http.ResponseWriter, r *http.Request) {
	a.execute(w, http.StatusOK, "rates", "modules", Page{Status: a.status(r.Context())})
}
