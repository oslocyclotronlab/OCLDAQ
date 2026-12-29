package main

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"maps"
	"mime/multipart"
	"net"
	"net/http"
	"net/http/cookiejar"
	"net/http/httptest"
	"net/url"
	"os"
	"os/exec"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"
)

func module(values map[string][]float64) ModuleSettings {
	return ModuleSettings{Slot: 2, Channels: values}
}

func form(tab Tab, m ModuleSettings) url.Values {
	data := settingsData{Tab: tab, Settings: m}
	values := url.Values{}
	for _, list := range m.Channels {
		for channel := range list {
			for _, p := range tab.Parameters {
				values.Set(parameterField(p.Name, channel), data.value(p, channel))
			}
			for _, bit := range tab.Bits {
				if data.ticked(bit.Number, channel) {
					values.Set(bitField(bit.Number, channel), "on")
				}
			}
			if tab.PileUp {
				values.Set(pileUpField(channel), string(rune('0'+data.pileUp(channel))))
			}
		}
	}
	return values
}

func TestOnlyChangedParametersAreWritten(t *testing.T) {
	tab := Tab{Parameters: []Parameter{{Name: "VOFFSET"}, {Name: "TAU"}, {Name: "INTEGRATOR"}},
		Bits: []Bit{{2, "", ""}, {5, "", ""}, {14, "", ""}}}
	m := module(map[string][]float64{
		"VOFFSET": {-0.29998474097810331, 0.1}, "TAU": {50, 47.300000000123}, "INTEGRATOR": {0, 0},
		channelBits: {1<<5 | 1<<8 | 1<<31, 1 << 2}})

	values := form(tab, m)
	changes, err := tab.ChannelChanges(values, m)
	if err != nil || len(changes.Channels) != 0 {
		t.Fatalf("a form without changes gives %v, %v", changes, err)
	}

	values.Set("p.TAU.0", " 51,5 ")
	values.Del("b.5.0")
	values.Set("b.14.1", "on")
	changes, err = tab.ChannelChanges(values, m)
	if err != nil {
		t.Fatal(err)
	}
	want := map[string][]float64{
		"TAU":       {51.5, 47.300000000123}, // the other channel keeps all its digits
		channelBits: {1<<8 | 1<<31, 1<<2 | 1<<14},
	}
	if !maps.EqualFunc(changes.Channels, want, slices.Equal) {
		t.Errorf("got %v, want %v", changes.Channels, want)
	}

	for _, bad := range []string{"", "abc", "1.2.3", "NaN", "0xZ"} {
		values.Set("p.TAU.1", bad)
		if _, err := tab.ChannelChanges(values, m); err == nil {
			t.Errorf("%q was accepted", bad)
		}
	}
}

func TestPileUpUsesTwoBits(t *testing.T) {
	tab, _ := findTab("channel")
	values := map[string][]float64{channelBits: {1<<15 | 1<<2}}
	for _, p := range tab.Parameters {
		values[p.Name] = []float64{0}
	}
	m := module(values)
	f := form(tab, m)
	if f.Get("pileup.0") != "1" {
		t.Fatalf("choice is %q", f.Get("pileup.0"))
	}
	f.Set("pileup.0", "2")
	changes, err := tab.ChannelChanges(f, m)
	if err != nil || changes.Channels[channelBits][0] != 1<<16|1<<2 {
		t.Errorf("got %v, %v", changes, err)
	}
}

func TestEveryBitIsOnOnePage(t *testing.T) {
	seen := map[int]string{pileUpShift: "pile-up", pileUpShift + 1: "pile-up"}
	for _, tab := range channelTabs {
		for _, bit := range tab.Bits {
			if seen[bit.Number] != "" {
				t.Errorf("bit %d is on two pages", bit.Number)
			}
			seen[bit.Number] = tab.ID
		}
	}
	if len(seen) != 22 {
		t.Errorf("%d bits, want 22", len(seen))
	}
}

func TestEverythingIsExplained(t *testing.T) {
	names := map[string]bool{}
	for _, tab := range append(channelTabs, moduleTab) {
		if len(tab.Help) == 0 {
			t.Errorf("%s has no explanation", tab.ID)
		}
		for _, bit := range tab.Bits {
			if bit.Help == "" {
				t.Errorf("bit %d of %s has no explanation", bit.Number, tab.ID)
			}
		}
		for _, p := range tab.Parameters {
			if names[p.Name] {
				t.Errorf("%s is on two pages", p.Name)
			}
			names[p.Name] = true
			if p.Help == "" && !strings.HasPrefix(p.Name, "QDCLen") {
				t.Errorf("%s has no explanation", p.Name)
			}
			next := 0 // the parts of a mask must cover all bits once
			for _, field := range p.Fields {
				first, last, found := strings.Cut(field.Bits, "–")
				if !found {
					last = first
				}
				if first != strconv.Itoa(next) {
					t.Errorf("%s: bits %s do not start at %d", p.Name, field.Bits, next)
				}
				n, err := strconv.Atoi(last)
				if err != nil {
					t.Error(err)
				}
				next = n + 1
			}
			if len(p.Fields) > 0 && next != 32 {
				t.Errorf("%s: %d bits are explained", p.Name, next)
			}
		}
	}
	if len(names) != 44 { // all in daq/hardware/parameters.cpp except the two with bits
		t.Errorf("%d parameters", len(names))
	}
}

// The numbers are from tables 3-6, 6-1 and 6-2 of the manual.
func TestRangesDependOnTheModule(t *testing.T) {
	delay := Parameter{Name: "ExternDelayLen", Min: 0, Max: 511}
	for _, c := range []struct {
		module Module
		want   string
	}{
		{Module{Revision: "F", ADCMsps: 500}, "0 – 5.11 µs in steps of 0.01 µs"},
		{Module{Revision: "F", ADCMsps: 250}, "0 – 4.088 µs in steps of 0.008 µs"},
		{Module{Revision: "D", ADCMsps: 100}, "0 – 2.55 µs in steps of 0.01 µs"},
	} {
		if got := delay.Range(c.module); got != c.want {
			t.Errorf("got %s, want %s", got, c.want)
		}
	}
	got := filterRanges(Module{ADCMsps: 250}, 3)
	if len(got) != 6 || got[2] != (FilterRange{3, "0.064", "0.128", "0.192", "8.128", true}) || got[5].Longest != "65.024" {
		t.Errorf("got %v", got)
	}
}

func TestHistory(t *testing.T) {
	h, err := OpenHistory(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	for _, version := range [][2]string{{"first", "a: 1\n"}, {"same", "a: 1\n"}, {"two\nlines", "a: 2\n"}, {"third", "a: 1\n"}} {
		if err := h.Save(version[0], version[1]); err != nil {
			t.Fatal(err)
		}
	}
	files, err := h.List()
	if err != nil {
		t.Fatal(err)
	}
	var comments []string
	for _, file := range files {
		comments = append(comments, file.Comment)
	}
	if want := []string{"third", "two lines", "first"}; !slices.Equal(comments, want) {
		t.Errorf("got %q, want %q", comments, want)
	}
	for _, name := range []string{"../secret", "", files[0].Name + "/../x"} {
		if _, _, err := h.Read(name); err == nil {
			t.Errorf("%q could be read", name)
		}
	}
}

// --- the whole program, with the real readout and its event generator ---

type browser struct {
	t      *testing.T
	server *httptest.Server
	client http.Client
	app    *App
}

func (b *browser) read(response *http.Response, err error) string {
	b.t.Helper()
	if err != nil {
		b.t.Fatal(err)
	}
	defer response.Body.Close()
	page, err := io.ReadAll(response.Body)
	if err != nil {
		b.t.Fatal(err)
	}
	return string(page)
}

func (b *browser) get(path string) string {
	b.t.Helper()
	return b.read(b.client.Get(b.server.URL + path))
}

func (b *browser) post(path string, values url.Values) string {
	b.t.Helper()
	return b.read(b.client.PostForm(b.server.URL+path, values))
}

func (b *browser) contains(page, text string) {
	b.t.Helper()
	if !strings.Contains(page, text) {
		b.t.Fatalf("%q is not on the page:\n%s", text, page)
	}
}

func (b *browser) waitFor(state string) {
	b.t.Helper()
	for range 200 {
		if strings.Contains(b.get("/badge"), "run-"+state+`"`) {
			return
		}
		time.Sleep(50 * time.Millisecond)
	}
	b.t.Fatalf("the state never became %s: %s", state, b.get("/live"))
}

// fields gives what a browser would send if the form is not changed.
func fields(page string) url.Values {
	values := url.Values{}
	for _, m := range regexp.MustCompile(`<input type="(\w+)"[^>]*? name="([^"]+)"[^>]*>`).FindAllStringSubmatch(page, -1) {
		if m[1] == "checkbox" {
			if strings.Contains(m[0], " checked") {
				values.Set(m[2], "on")
			}
			continue
		}
		value := regexp.MustCompile(` value="([^"]*)"`).FindStringSubmatch(m[0])
		if value != nil {
			values.Set(m[2], value[1])
		}
	}
	for _, m := range regexp.MustCompile(`(?s)<select name="([^"]+)".*?value="(\d+)" selected`).FindAllStringSubmatch(page, -1) {
		values.Set(m[1], m[2])
	}
	return values
}

func freeAddress(t *testing.T) string {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	return listener.Addr().String()
}

// program starts a program that runs until the end of the test.
func program(t *testing.T, path string, arguments ...string) {
	command := exec.Command(path, arguments...)
	command.Stderr = os.Stderr
	if err := command.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		_ = command.Process.Signal(syscall.SIGTERM)
		_ = command.Wait()
	})
}

func start(t *testing.T) *browser { return startWithLogbook(t, nil) }

func startWithLogbook(t *testing.T, logbook *Logbook) *browser {
	readout := os.Getenv("OCLDAQ_READOUT")
	if readout == "" {
		t.Skip("set OCLDAQ_READOUT to the ocldaq-readout program to run this test")
	}
	address, onlineAddress := freeAddress(t), freeAddress(t)
	program(t, readout, "--source", "generator", "--listen", address, "--output", t.TempDir())
	if online := os.Getenv("OCLDAQ_ONLINE"); online != "" {
		program(t, online, "--calibration", "../example-calibration.yml", "--readout", "http://"+address, "--listen", onlineAddress)
	}
	history, err := OpenHistory(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	rates, err := OpenRates(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	app := NewApp(NewReadout("http://"+address), history, NewOnline("http://"+onlineAddress), logbook, nil, rates)
	ctx, cancel := context.WithCancel(t.Context())
	var watching sync.WaitGroup
	watching.Go(func() { app.WatchSettings(ctx) })
	watching.Go(func() { app.WatchRates(ctx) })
	if logbook != nil {
		watching.Go(func() { app.WatchRuns(ctx) })
		watching.Go(func() { logbook.Deliver(ctx) })
	}
	server := httptest.NewServer(app.Handler())
	t.Cleanup(func() {
		server.Close()
		cancel()
		watching.Wait()
	})
	jar, _ := cookiejar.New(nil)
	b := &browser{t, server, http.Client{Jar: jar}, app}
	b.waitFor("off")
	if os.Getenv("OCLDAQ_ONLINE") != "" { // it can start later than the readout
		for range 200 {
			var list any
			if app.online.get(ctx, "/api/histograms", &list) == nil {
				return b
			}
			time.Sleep(50 * time.Millisecond)
		}
		t.Fatal("ocldaq-online does not answer")
	}
	return b
}

func TestRunFromStartToEnd(t *testing.T) {
	b := start(t)
	b.contains(b.get("/settings"), "have been booted")
	b.contains(b.post("/run/start", nil), "Cannot start a run now: the crate is off.")
	b.post("/boot", nil)
	b.waitFor("ready")

	b.contains(b.post("/run/start", url.Values{"name": {"../x"}}), "The run name can only have")
	b.contains(b.post("/run/start", url.Values{"minutes": {"-1"}}), "more than 0 minutes")
	page := b.post("/run/start", url.Values{"name": {"test-1"}, "comment": {`<b>60Co</b>`}})
	b.waitFor("running")
	b.contains(b.get("/"), "Stop run")
	b.contains(b.get("/live?state=running"), "&lt;b&gt;60Co&lt;/b&gt;")
	if strings.Contains(page, "<b>60Co") {
		t.Error("the comment is used as HTML")
	}
	b.contains(b.get("/settings/2/energy"), "<fieldset disabled>")
	b.post("/run/stop", nil)
	b.waitFor("ready")
	page = b.get("/")
	b.contains(page, "finished")
	b.contains(page, "Last run")

	b.post("/run/start", url.Values{"minutes": {"0,005"}})
	b.waitFor("ready") // stops by itself
}

func TestSettingsFromStartToEnd(t *testing.T) {
	b := start(t)
	b.post("/boot", nil)
	b.waitFor("ready")

	b.contains(b.get("/settings/2/cfd"), "p.RESET_DELAY.0") // it delays the search of the CFD
	old := fields(b.get("/settings/2/trigger"))
	b.contains(b.post("/settings/2/trigger", old), "nothing to change")
	values := fields(b.get("/settings/2/trigger"))
	values.Set("p.TRIGGER_THRESHOLD.4", "37.5")
	values.Set("copy", "3")
	values.Set("comment", "Noise in LaBr 4")
	b.contains(b.post("/settings/2/trigger", values), "The new settings are in use.")
	for _, path := range []string{"/settings/2/trigger", "/settings/3/trigger"} {
		if got := fields(b.get(path)).Get("p.TRIGGER_THRESHOLD.4"); got != "37.5" {
			t.Errorf("%s: the threshold is %q", path, got)
		}
	}

	// The page from before the change must not undo it.
	b.contains(b.post("/settings/2/trigger", old), "changed by someone else")
	values = fields(b.get("/settings/2/trigger"))
	values.Set("p.TRIGGER_THRESHOLD.4", "-5")
	page := b.post("/settings/2/trigger", values)
	b.contains(page, "TRIGGER_THRESHOLD cannot be -5")
	b.contains(page, `value="-5"`) // what the user wrote is still there

	values = fields(b.get("/settings/4/module"))
	values.Set("p.TrigConfig1.0", "0xFF")
	b.contains(b.post("/settings/4/module", values), "The new settings are in use.")
	if got := fields(b.get("/settings/4/module")).Get("p.TrigConfig1.0"); got != "0x000000FF" {
		t.Errorf("TrigConfig1 is %q", got)
	}

	// Back to the settings from before the first change.
	page = b.get("/history")
	b.contains(page, "Noise in LaBr 4")
	names := regexp.MustCompile(`href="/history/([\d-]+)"`).FindAllStringSubmatch(page, -1)
	if len(names) != 3 {
		t.Fatalf("%d versions, want 3:\n%s", len(names), page)
	}
	b.contains(b.post("/history/"+names[2][1]+"/use", nil), "The settings are in use.")
	if got := fields(b.get("/settings/3/trigger")).Get("p.TRIGGER_THRESHOLD.4"); got != "50" {
		t.Errorf("the threshold is %q", got)
	}

	upload := func(text string) string {
		var body bytes.Buffer
		writer := multipart.NewWriter(&body)
		file, _ := writer.CreateFormFile("file", "my.yml")
		_, _ = io.WriteString(file, text)
		writer.Close()
		return b.read(b.client.Post(b.server.URL+"/history", writer.FormDataContentType(), &body))
	}
	b.contains(upload("nonsense"), "there is no &#39;xia:&#39; section")
	b.contains(upload("xia: {modules: [{slot: 2, channels: {TAU: 33}}]}"), "From the file my.yml")
	if got := fields(b.get("/settings/2/energy")).Get("p.TAU.9"); got != "33" {
		t.Errorf("TAU is %q", got)
	}
}

func TestScope(t *testing.T) {
	b := start(t)
	b.contains(b.get("/scope"), "have been booted")
	b.contains(b.get("/scope/2/0/adc"), "There is no such channel")
	b.post("/boot", nil)
	b.waitFor("ready")

	b.contains(b.get("/scope"), `data-url="/scope/2/0/adc/data"`)
	b.contains(b.get("/scope/3/15/adc"), `data-maximum="16383"`)
	for _, path := range []string{"/scope/3/16/adc", "/scope/3/x/adc", "/scope/9/0/adc", "/scope/3/0/nonsense"} {
		b.contains(b.get(path), "There is no such channel")
	}
	samples := func(path string) (n int, problem string) {
		var answer struct {
			Samples []float64
			Error   string
		}
		if err := json.Unmarshal([]byte(b.get(path)), &answer); err != nil {
			t.Fatal(err)
		}
		return len(answer.Samples), answer.Error
	}
	if n, problem := samples("/scope/2/3/adc/data"); n != 8192 {
		t.Errorf("%d samples: %s", n, problem)
	}
	if n, problem := samples("/scope/2/3/baselines/data"); n != 3640 {
		t.Errorf("%d baselines: %s", n, problem)
	}
	if _, problem := samples("/scope/5/3/baselines/data"); !strings.Contains(problem, "Rev H") {
		t.Errorf("error is %q", problem)
	}
	if _, problem := samples("/scope/2/3/event/data"); !strings.Contains(problem, "only be shown during a run") {
		t.Errorf("error is %q", problem)
	}

	b.contains(b.get("/scope/2/3/event"), "does not record traces")
	b.contains(b.get("/scope/2/all/adc"), `id="overview"`)
	b.contains(b.get("/scope/2/all/adc/data"), `"channels":[{`)
	b.contains(b.get("/scope/2/all/event"), "There is no such channel")
	values := fields(b.get("/settings/2/channel"))
	values.Set("b.8.3", "on")
	b.contains(b.post("/settings/2/channel", values), "The new settings are in use.")
	if strings.Contains(b.get("/scope/2/3/event"), "does not record traces") {
		t.Error("the page says that there are no traces")
	}
	b.post("/run/start", nil)
	b.waitFor("running")
	b.contains(b.get("/scope"), `data-url="/scope/2/0/event/data"`)
	found := false
	for range 100 {
		if n, _ := samples("/scope/2/3/event/data"); n > 0 {
			found = true
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if !found {
		t.Error("no trace from the run")
	}
	if _, problem := samples("/scope/2/3/adc/data"); !strings.Contains(problem, "running") {
		t.Errorf("error is %q", problem)
	}
	b.post("/run/stop", nil)
	b.waitFor("ready")
}

func TestScopeChangesSettings(t *testing.T) {
	b := start(t)
	b.post("/boot", nil)
	b.waitFor("ready")
	page := b.get("/scope/2/3/adc")
	old := fields(page)
	b.contains(b.post("/scope/2/3/adc/filters", old), "There was nothing to change.")
	values := fields(b.get("/scope/2/3/adc"))
	values.Set("p.TAU.3", "47,5")
	b.contains(b.post("/scope/2/3/adc/filters", values), "The filters are in use.")
	settings := fields(b.get("/settings/2/energy"))
	if settings.Get("p.TAU.3") != "47.5" || settings.Get("p.TAU.4") != "50" {
		t.Errorf("TAU is %q and %q", settings.Get("p.TAU.3"), settings.Get("p.TAU.4"))
	}
	b.contains(b.post("/scope/2/3/adc/filters", old), "changed by someone else")
	values = fields(b.get("/scope/2/3/adc"))
	values.Set("p.TAU.3", "x")
	b.contains(b.post("/scope/2/3/adc/filters", values), "is not a number")

	b.contains(b.post("/scope/2/all/adc/offsets", nil), "The offsets have been adjusted.")
	b.contains(b.post("/scope/2/3/baselines/baseline-cut", nil), "The baseline cut has been found.")
	b.contains(b.get("/scope/2/3/baselines"), "Now it is 40.")
	b.contains(b.post("/scope/5/3/baselines/baseline-cut", nil), "Rev H")
	b.contains(b.post("/scope/2/all/baselines/baseline-cut", nil), "There is no such action")
	history := b.get("/history")
	b.contains(history, "Filters from the scope, slot 2 channel 3")
	b.contains(history, "Found baseline cut, slot 2 channel 3")

	b.contains(b.get("/scope/2/3/energy"), "“Histogram” is off")
	b.contains(b.post("/scope/2/3/energy/start", nil), "Stop measuring")
	b.waitFor("measuring")
	b.contains(b.get("/"), "Energies are being measured")
	b.contains(b.post("/run/start", nil), "Cannot start a run now")
	b.post("/scope/2/3/energy/stop", nil)
	b.waitFor("ready")
	b.contains(b.get("/scope/2/3/energy/data"), `"samples":[0,`)
	b.contains(b.get("/scope/2/all/energy/data"), `"channels":[{`)
}

func TestAllLinksWork(t *testing.T) {
	b := start(t)
	b.post("/boot", nil)
	b.waitFor("ready")
	seen := map[string]bool{"/": true}
	for queue := []string{"/"}; len(queue) > 0; queue = queue[1:] {
		response, err := b.client.Get(b.server.URL + queue[0])
		if err != nil {
			t.Fatal(err)
		}
		body, _ := io.ReadAll(response.Body)
		response.Body.Close()
		if response.StatusCode != http.StatusOK {
			t.Errorf("%s gives %s", queue[0], response.Status)
		}
		for _, m := range regexp.MustCompile(`(?:href|src)="(/[^"]*)"`).FindAllStringSubmatch(string(body), -1) {
			// One channel and one module of the scope are enough.
			if other := regexp.MustCompile(`^/scope/(\d+)/(\d+)/`).FindStringSubmatch(m[1]); other != nil && (other[1] != "2" || other[2] != "0") {
				continue
			}
			if !seen[m[1]] {
				seen[m[1]] = true
				queue = append(queue, m[1])
			}
		}
	}
	for _, path := range []string{"/settings/2", "/settings/5", "/settings/2/channel", "/scope/2/0/energy", "/history", "/histograms", "/logbook", "/rates"} {
		if !seen[path] {
			t.Errorf("there is no link to %s", path)
		}
	}
	b.contains(b.get("/settings/2/input"), "TRIGGER_THRESHOLD") // an old bookmark
	b.contains(b.get("/settings/9"), "There is no module in this slot")
}

func TestOtherWebSitesAreRefused(t *testing.T) {
	history, _ := OpenHistory(t.TempDir())
	app := NewApp(NewReadout("http://127.0.0.1:1"), history, NewOnline("http://127.0.0.1:1"), nil, nil, nil)
	request := httptest.NewRequest(http.MethodPost, "/run/stop", nil)
	request.Header.Set("Sec-Fetch-Site", "cross-site")
	response := httptest.NewRecorder()
	app.Handler().ServeHTTP(response, request)
	if response.Code != http.StatusForbidden {
		t.Errorf("got %d", response.Code)
	}
}

func TestPagesWithoutReadout(t *testing.T) {
	history, _ := OpenHistory(t.TempDir())
	app := NewApp(NewReadout("http://127.0.0.1:1"), history, NewOnline("http://127.0.0.1:1"), nil, nil, nil)
	for _, path := range []string{"/", "/live", "/badge", "/settings", "/settings/2/energy", "/history", "/scope", "/scope/2/0/adc", "/scope/2/0/adc/data"} {
		response := httptest.NewRecorder()
		app.Handler().ServeHTTP(response, httptest.NewRequest(http.MethodGet, path, nil))
		if response.Code >= 500 && response.Code != http.StatusBadGateway {
			t.Errorf("%s: %d", path, response.Code)
		}
		if path == "/" && !strings.Contains(response.Body.String(), "No contact with the readout") {
			t.Errorf("no explanation: %s", response.Body)
		}
	}
}
