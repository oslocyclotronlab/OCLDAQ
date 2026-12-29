package main

import (
	"encoding/csv"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

var testDetectors = []Detector{
	{0, 2, 1, "labr", 1}, {0, 2, 0, "labr", 0}, {0, 3, 0, "eDet", 0},
	{1, 2, 2, "ppac", 0}, // in another crate
	{0, 9, 0, "ppac", 1}} // not there

func sampleAt(at time.Time, run string, rate float32) RateSample {
	return RateSample{Time: at, Run: run, Modules: []SlotRate{
		{Slot: 2, Input: []float32{rate, 2 * rate, 5}, Output: []float32{1, 2, 3}, Bytes: 1000},
		{Slot: 3, Input: []float32{7}, Output: []float32{6}, Bytes: 500}}}
}

func openRates(t *testing.T, folder string) *Rates {
	t.Helper()
	rates, err := OpenRates(folder)
	if err != nil {
		t.Fatal(err)
	}
	return rates
}

func TestRatesAreInGroups(t *testing.T) {
	samples := []RateSample{sampleAt(time.Now(), "a", 10)}
	for _, test := range []struct {
		what, names string
		output      bool
		values      []float64
	}{
		{"", "labr,eDet,Slot 2", false, []float64{30, 7, 5}},
		{"", "labr,eDet,Slot 2", true, []float64{3, 6, 3}},
		{"labr", "labr 0,labr 1", false, []float64{10, 20}},
		{"Slot 2", "Slot 2 channel 2", false, []float64{5}},
		{"data", "Slot 2,Slot 3", false, []float64{1000, 500}},
		{"nothing", "", false, nil},
	} {
		names := []string{}
		for i, group := range rateGroups(test.what, samples, testDetectors) {
			names = append(names, group.name)
			if value, found := group.value(samples[0], test.output); !found || i >= len(test.values) || value != test.values[i] {
				t.Errorf("%q: %s is %v", test.what, group.name, value)
			}
		}
		if got := strings.Join(names, ","); got != test.names {
			t.Errorf("%q gives %s, want %s", test.what, got, test.names)
		}
	}
}

func TestRatesAreKept(t *testing.T) {
	folder := t.TempDir()
	rates := openRates(t, folder)
	start := time.Now().Add(-time.Hour).Truncate(averageTime)
	for i := range 25 {
		run, rate := "a", float32(i)
		if i >= 15 { // a new run starts a new average
			run = "b"
		}
		if err := rates.Add(sampleAt(start.Add(time.Duration(i)*time.Second), run, rate)); err != nil {
			t.Fatal(err)
		}
	}
	if err := rates.Finish(); err != nil {
		t.Fatal(err)
	}
	if err := rates.SetDetectors(testDetectors); err != nil {
		t.Fatal(err)
	}
	// Half a line, as after a power cut. The next line must still be readable.
	files, _ := filepath.Glob(filepath.Join(folder, "*.jsonl"))
	last := files[len(files)-1]
	data, _ := os.ReadFile(last)
	if err := os.WriteFile(last, append(data, "\n{\"time\":\"20"...), 0o644); err != nil {
		t.Fatal(err)
	}

	rates = openRates(t, folder)
	if len(rates.Detectors()) != len(testDetectors) {
		t.Error("the detectors are gone")
	}
	var got []float32
	samples, _ := rates.between(start, time.Now())
	for _, sample := range samples {
		got = append(got, sample.Modules[0].Input[0])
	}
	if want := []float32{4.5, 12, 17, 22}; !equalRates(got, want) {
		t.Errorf("averages are %v, want %v", got, want)
	}
	if err := rates.Add(sampleAt(time.Now(), "c", 1)); err != nil {
		t.Fatal(err)
	}
	if err := rates.Finish(); err != nil {
		t.Fatal(err)
	}
	if n := len(openRates(t, folder).averages); n != 5 {
		t.Errorf("%d averages after a half line, want 5", n)
	}
}

func equalRates(a, b []float32) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func TestGraphsHaveGapsBetweenRuns(t *testing.T) {
	rates := openRates(t, t.TempDir())
	now := time.Now().Truncate(time.Second)
	for i := 600; i >= 0; i-- {
		if i > 200 && i < 300 {
			continue
		}
		run := "a"
		if i <= 200 {
			run = "b"
		}
		if err := rates.Add(sampleAt(now.Add(-time.Duration(i)*time.Second), run, 10)); err != nil {
			t.Fatal(err)
		}
	}
	from := now.Add(-10 * time.Minute)
	samples, averaged := rates.between(from, now)
	got := graphs(samples, averaged, testDetectors, "labr", false, from, now)
	if len(got.Runs) != 2 || got.Step != 2 || len(got.Series) != 2 {
		t.Fatalf("got %d runs, steps of %v s and %d series", len(got.Runs), got.Step, len(got.Series))
	}
	empty := 0
	for i, value := range got.Series[1].Values {
		if value == nil {
			empty++
			if age := float64(now.Unix()) - got.Times[i]; age < 199 || age > 301 {
				t.Errorf("no value %v s ago", age)
			}
		} else if *value != 20 {
			t.Errorf("value %v, want 20", *value)
		}
	}
	if empty < 48 || empty > 50 {
		t.Errorf("%d empty steps", empty)
	}
	if got.Series[1].Newest == nil || got.Series[1].Channels[0] != "slot 2 channel 1" {
		t.Errorf("newest %v, channels %v", got.Series[1].Newest, got.Series[1].Channels)
	}

	// A detector that stops, one that has few counts, and a channel without a name.
	for i, want := range []int{0, 1} {
		quiet := []RateSample{}
		for s := 12; s >= 0; s-- {
			sample := sampleAt(now.Add(-time.Duration(s)*time.Second), "b", 0)
			sample.Modules[0].Input = []float32{0, 3, 0}
			if i == 0 && s == 4 {
				sample.Modules[0].Input[0] = 1
			}
			quiet = append(quiet, sample)
		}
		series := graphs(quiet, false, testDetectors, "", false, from, now).Series
		if series[0].Silent != want || series[2].Silent != 0 {
			t.Errorf("%d and %d are silent, want %d and 0", series[0].Silent, series[2].Silent, want)
		}
	}

	// Averages over 10 s in a long graph must not leave holes in it.
	from = now.Add(-6 * time.Hour)
	samples, averaged = rates.between(from, now)
	got = graphs(samples, averaged, testDetectors, "", false, from, now)
	if len(got.Times) > maximumSteps+1 {
		t.Errorf("%d steps", len(got.Times))
	}
	if last := got.Series[0].Values[len(got.Times)-2]; last == nil {
		t.Error("a hole in the last hour")
	}
}

func TestRatesDuringARun(t *testing.T) {
	b := start(t)
	b.contains(b.get("/rates"), "All detectors")
	if err := b.app.rates.SetDetectors([]Detector{{0, 2, 0, "labr", 0}, {0, 2, 1, "labr", 1}}); err != nil {
		t.Fatal(err)
	}
	b.post("/boot", nil)
	b.waitFor("ready")
	b.post("/run/start", nil)
	b.waitFor("running")
	var got RateGraphs
	for deadline := time.Now().Add(15 * time.Second); time.Now().Before(deadline); time.Sleep(200 * time.Millisecond) {
		if err := json.Unmarshal([]byte(b.get("/rates/data?show=labr&time=10m")), &got); err != nil {
			t.Fatal(err)
		}
		if len(got.Series) > 0 {
			break
		}
	}
	if len(got.Series) != 2 || got.Series[0].Newest == nil || *got.Series[0].Newest < 10 {
		t.Fatalf("got %+v", got)
	}
	b.contains(b.get("/rates?show=labr"), `data-show="labr"`)
	b.contains(b.get("/rates/modules"), "MB/s")
	lines, err := csv.NewReader(strings.NewReader(b.get("/rates/file?show=labr"))).ReadAll()
	if err != nil || len(lines) < 2 || strings.Join(lines[0], ",") != "time,run,labr 0,labr 1" {
		t.Errorf("file is %v, %v", lines, err)
	}
	b.post("/run/stop", nil)
	b.waitFor("ready")
}
