package main

import (
	"encoding/json"
	"net/http"
	"net/url"
	"os"
	"strings"
	"testing"
	"time"
)

func TestHistogramsAreInGroups(t *testing.T) {
	list := []Histogram{{ID: "ede_spectra_b0f0"}, {ID: "ede_spectra_raw_b0f0"}, {ID: "thickness"},
		{ID: "mine/a"}, {ID: "singles/labr/energy_labr", Entries: 3}, {ID: "singles/labr/x", Entries: 2}}
	var titles []string
	for _, group := range groupHistograms(list, "thickness") {
		titles = append(titles, group.Title)
		if group.Open != (group.Title == "particles") {
			t.Errorf("%s: open is %v", group.Title, group.Open)
		}
		if group.Title == "singles/labr" && (group.Entries != 5 || group.Histograms[0].Name() != "energy_labr") {
			t.Errorf("got %v", group)
		}
	}
	if got, want := strings.Join(titles, "|"), "singles/labr|particles|ΔE–E|ΔE–E, uncalibrated|mine"; got != want {
		t.Errorf("got %s, want %s", got, want)
	}
}

func TestFollowing(t *testing.T) {
	for _, c := range []struct {
		data, missed, lost uint64
		want               string
	}{{0, 0, 0, "100"}, {1000, 500, 0, "100"}, {1000, 500, 100, "80.0"}, {1e9, 0, 1, "99.9"}} {
		if got := (OnlineStatus{DataBytes: c.data, MissedBytes: c.missed, LostBytes: c.lost}).Following(); got != c.want {
			t.Errorf("%v gives %s", c, got)
		}
	}
}

func TestHistogramsWithoutTheSort(t *testing.T) {
	t.Setenv("OCLDAQ_ONLINE", "")
	b := start(t)
	b.contains(b.get("/histograms"), "Ocldaq-online is not running")
	b.contains(b.get("/histograms/data?id=x"), "Ocldaq-online is not running")
	b.contains(b.get("/logbook"), "Runs are not written in a logbook")
	b.contains(b.post("/histograms/logbook", nil), "There is no logbook")
}

func TestHistogramsDuringARun(t *testing.T) {
	if os.Getenv("OCLDAQ_ONLINE") == "" {
		t.Skip("set OCLDAQ_ONLINE to the ocldaq-online program to run this test")
	}
	b := start(t)
	b.contains(b.get("/histograms"), "There are no histograms yet")
	b.post("/boot", nil)
	b.waitFor("ready")
	b.post("/run/start", url.Values{"name": {"with-histograms"}})
	b.waitFor("running")

	var data struct {
		Info   struct{ Entries int }
		Counts []int
		Y      *Axis
	}
	for range 100 {
		_ = json.Unmarshal([]byte(b.get("/histograms/data?id=singles/labr/energy_cal_labr&xbins=100&ybins=16")), &data)
		if data.Info.Entries > 1000 {
			break
		}
		time.Sleep(50 * time.Millisecond)
	}
	if data.Info.Entries <= 1000 || len(data.Counts) != 1600 || data.Y == nil {
		t.Fatalf("got %d entries and %d counts", data.Info.Entries, len(data.Counts))
	}
	page := b.get("/histograms")
	b.contains(page, `data-id="singles/labr/energy_cal_labr"`) // the first with counts
	b.contains(page, "Slot 5 is not sorted")
	b.contains(page, `<option>15</option>`)
	b.contains(b.get("/histograms?id=nothing"), "There is no histogram nothing.")

	response, err := b.client.Get(b.server.URL + "/histograms/status?empty=yes")
	if err != nil {
		t.Fatal(err)
	}
	response.Body.Close()
	if response.Header.Get("HX-Refresh") != "true" {
		t.Error("an empty page is not loaded again")
	}
	response, err = b.client.Get(b.server.URL + "/histograms/file")
	if err != nil {
		t.Fatal(err)
	}
	if name := response.Header.Get("Content-Disposition"); name != "attachment; filename=with-histograms-online.root" {
		t.Errorf("the name is %s", name)
	}
	if file := b.read(response, nil); !strings.HasPrefix(file, "root") || response.StatusCode != http.StatusOK {
		t.Error("this is not a ROOT file")
	}
	b.contains(b.post("/histograms/start-again", url.Values{"id": {"thickness"}}), "start from zero")
	b.post("/run/stop", nil)
	b.waitFor("ready")
}
