package main

import (
	"bytes"
	"encoding/json"
	"io"
	"maps"
	"mime"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

// elog behaves like elogNG, as far as we use it.
type elog struct {
	*httptest.Server
	mu       sync.Mutex
	down     bool
	noRuns   bool
	refuse   bool // entries
	requests []elogRequest
}

type elogRequest struct {
	What, Key string
	Body      map[string]any
	Files     map[string]string
}

func newElog(t *testing.T) *elog {
	e := &elog{}
	e.Server = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		e.mu.Lock()
		defer e.mu.Unlock()
		problem := func(code int, detail string) {
			w.WriteHeader(code)
			_ = json.NewEncoder(w).Encode(map[string]string{"detail": detail})
		}
		what := r.Method + " " + strings.TrimPrefix(r.URL.Path, "/api/v1/logbooks/ocl")
		switch {
		case e.down:
			problem(http.StatusServiceUnavailable, "the database is away")
			return
		case r.Header.Get("Authorization") != "Bearer secret":
			problem(http.StatusUnauthorized, "bad token")
			return
		case !strings.HasPrefix(r.URL.Path, "/api/v1/logbooks/ocl"):
			problem(http.StatusNotFound, "not found")
			return
		case r.Method == http.MethodGet:
			_ = json.NewEncoder(w).Encode(map[string]any{"settings": map[string]bool{"runs_enabled": !e.noRuns}})
			return
		case strings.Contains(what, "/runs") && (e.noRuns || strings.HasSuffix(what, "/test-3")):
			problem(http.StatusUnprocessableEntity, "this should not be asked for")
			return
		case e.refuse && what == "POST /entries":
			problem(http.StatusUnprocessableEntity, "Type is required")
			return
		}
		request := elogRequest{What: what, Key: r.Header.Get("Idempotency-Key"), Files: map[string]string{}}
		kind, parameters, _ := mime.ParseMediaType(r.Header.Get("Content-Type"))
		if kind == "multipart/form-data" {
			form, err := multipart.NewReader(r.Body, parameters["boundary"]).ReadForm(1 << 20)
			if err != nil {
				t.Error(err)
				return
			}
			_ = json.Unmarshal([]byte(form.Value["entry"][0]), &request.Body)
			for _, header := range form.File["files"] {
				file, _ := header.Open()
				data, _ := io.ReadAll(file)
				request.Files[header.Filename] = string(data)
			}
		} else {
			_ = json.NewDecoder(r.Body).Decode(&request.Body)
		}
		e.requests = append(e.requests, request)
		_, _ = w.Write([]byte(`{"id": 42}`))
	}))
	t.Cleanup(e.Close)
	return e
}

func (e *elog) set(change func()) {
	e.mu.Lock()
	defer e.mu.Unlock()
	change()
}

// got waits for a number of requests.
func (e *elog) got(t *testing.T, number int) []elogRequest {
	t.Helper()
	for range 300 {
		e.mu.Lock()
		list := e.requests
		e.mu.Unlock()
		if len(list) >= number {
			return list
		}
		time.Sleep(50 * time.Millisecond)
	}
	t.Fatalf("only got %d requests, not %d", len(e.requests), number)
	return nil
}

func logbookFile(t *testing.T, address string) string {
	folder := t.TempDir()
	settings, _ := json.Marshal(map[string]any{"address": address, "logbook": "ocl", "token_file": "token",
		"attributes": map[string]string{"Type": "Run"}})
	for name, content := range map[string]string{"logbook.json": string(settings), "token": "secret\n"} {
		if err := os.WriteFile(filepath.Join(folder, name), []byte(content), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	return filepath.Join(folder, "logbook.json")
}

func openLogbook(t *testing.T, path string) *Logbook {
	t.Helper()
	l, err := OpenLogbook(path)
	if err != nil {
		t.Fatal(err)
	}
	return l
}

func TestLogbookSettings(t *testing.T) {
	folder := t.TempDir()
	path := filepath.Join(folder, "logbook.json")
	for content, want := range map[string]string{
		`{"address": "elog.example.org", "logbook": "ocl", "token_file": "t"}`:         "https://",
		`{"address": "https://elog.example.org", "token_file": "t"}`:                   "are needed",
		`{"address": "https://elog.example.org", "logbok": "ocl"}`:                     "logbok",
		`{"address": "https://elog.example.org", "logbook": "ocl", "token_file": "t"}`: "no such file",
	} {
		_ = os.WriteFile(path, []byte(content), 0o600)
		if _, err := OpenLogbook(path); err == nil || !strings.Contains(err.Error(), want) {
			t.Errorf("%s gives %v", content, err)
		}
	}
}

func TestMessagesWaitForTheLogbook(t *testing.T) {
	e := newElog(t)
	path := logbookFile(t, e.URL)
	l := openLogbook(t, path)
	e.set(func() { e.down = true })
	for _, subject := range []string{"first", "second"} {
		if err := l.Write(subject, "text", []LogbookFile{{"a.png", []byte("picture")}, {"a.png", []byte("other")}}); err != nil {
			t.Fatal(err)
		}
	}
	if l.deliverFirst(t.Context()) {
		t.Error("nothing could be sent")
	}
	if s := l.Status(); s.Waiting != 2 || s.Error != "The database is away." || s.Problems() != "2 waiting" {
		t.Errorf("status is %+v", s)
	}

	// The program is started again, and the logbook is back. Now it does not
	// like the first one.
	l = openLogbook(t, path)
	e.set(func() { e.down, e.refuse = false, true })
	if !l.deliverFirst(t.Context()) {
		t.Error("the next one can be tried")
	}
	e.set(func() { e.refuse = false })
	l.deliverFirst(t.Context())
	s := l.Status()
	if s.Waiting != 0 || len(s.Refused) != 1 || s.Refused[0].Subject != "first" || s.Refused[0].Error != "Type is required." {
		t.Fatalf("status is %+v", s)
	}
	if len(s.Sent) != 1 || s.Sent[0].Link != e.URL+"/entries/42" {
		t.Errorf("sent: %+v", s.Sent)
	}
	r := e.got(t, 1)[0]
	if r.Body["subject"] != "second" || r.Key == "" || r.Body["attributes"].(map[string]any)["Type"] != "Run" {
		t.Errorf("got %+v", r)
	}

	// The wrong token or logbook can be corrected later, so nothing is refused.
	l.token = "wrong"
	_ = l.Write("third", "", nil)
	if l.deliverFirst(t.Context()) || !strings.Contains(l.Status().Error, "does not accept the token") {
		t.Errorf("status is %+v", l.Status())
	}
	l.token = "secret"
	l.settings.Logbook = "other"
	if l.deliverFirst(t.Context()) || !strings.Contains(l.Status().Error, "no logbook other") {
		t.Errorf("status is %+v", l.Status())
	}
}

func TestRunsAreWrittenInTheLogbook(t *testing.T) {
	e := newElog(t)
	path := logbookFile(t, e.URL)
	b := startWithLogbook(t, openLogbook(t, path))
	b.contains(b.get("/logbook"), e.URL+"/logbooks/ocl")
	b.post("/boot", nil)
	b.waitFor("ready")
	b.post("/run/start", url.Values{"name": {"test-1"}, "comment": {"60Co | *source*"}})
	b.waitFor("running")
	first := e.got(t, 1)[0]
	if first.What != "POST /runs" || first.Body["name"] != "test-1" || first.Body["title"] != "60Co | *source*" {
		t.Errorf("got %+v", first)
	}
	b.post("/run/stop", nil)
	b.waitFor("ready")
	list := e.got(t, 3)
	if list[1].What != "PATCH /runs/test-1" || list[1].Body["state"] != "finished" || list[1].Body["stopped_at"] == nil {
		t.Errorf("got %+v", list[1])
	}
	if list[2].What != "POST /entries" || list[2].Body["subject"] != "Run test-1 finished: 60Co | *source*" {
		t.Errorf("got %+v", list[2])
	}
	text := list[2].Body["body"].(string)
	for _, want := range []string{`60Co \| \*source\*`, "run:test-1", "| Events | "} {
		if !strings.Contains(text, want) {
			t.Errorf("%q is not in %s", want, text)
		}
	}
	if !strings.Contains(list[2].Files["test-1.yml"], "TRIGGER_THRESHOLD") {
		t.Errorf("the files are %v", maps.Keys(list[2].Files))
	}

	// A logbook without a list of runs still gets the entry. The run is very
	// short, so it is only seen when it has ended.
	e.set(func() { e.noRuns = true })
	b.post("/run/start", url.Values{"name": {"test-2"}, "minutes": {"0.001"}})
	if r := e.got(t, 4)[3]; r.What != "POST /entries" || !strings.HasPrefix(r.Body["subject"].(string), "Run test-2 finished") {
		t.Errorf("got %+v", r)
	}
	if notice := b.get("/logbook"); strings.Contains(notice, "not up to date") {
		t.Error("there is a warning about a list that is not used")
	}

	// The list refuses something, but the entry is still made.
	e.set(func() { e.noRuns = false })
	b.waitFor("ready")
	b.post("/run/start", url.Values{"name": {"test-3"}, "minutes": {"0.001"}})
	if r := e.got(t, 6)[5]; r.What != "POST /entries" {
		t.Errorf("got %+v", r)
	}
	b.contains(b.get("/logbook"), "Run test-3 is not up to date")

	// A plot, which is first refused.
	e.set(func() { e.refuse = true })
	var form bytes.Buffer
	writer := multipart.NewWriter(&form)
	_ = writer.WriteField("id", "singles/labr/energy_labr")
	_ = writer.WriteField("comment", "Look at this")
	_ = writer.WriteField("fit", "Gaussian: μ = 1332")
	part, _ := writer.CreateFormFile("picture", "x.png")
	_, _ = part.Write([]byte("PNG"))
	writer.Close()
	b.contains(b.read(b.client.Post(b.server.URL+"/histograms/logbook", writer.FormDataContentType(), &form)), "Given to the logbook")
	var page string
	for range 100 {
		if page = b.get("/logbook"); strings.Contains(page, "Type is required") {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	b.contains(page, "1 refused")
	_, rest, _ := strings.Cut(page, `formaction="`)
	again, _, _ := strings.Cut(rest, `"`)
	e.set(func() { e.refuse = false })
	b.post(again, nil)
	r := e.got(t, 7)[6]
	if r.Files["energy_labr.png"] != "PNG" || !strings.Contains(r.Body["body"].(string), "Look at this\n\nHistogram `singles/labr/energy_labr`") {
		t.Errorf("got %+v", r)
	}
	b.contains(b.post("/logbook/../x/delete", nil), "404")
	b.contains(b.post("/logbook/nothing/delete", nil), "no such message")

	// Nothing is reported twice when the program starts again.
	time.Sleep(1200 * time.Millisecond)
	if n := len(e.got(t, 7)); n != 7 {
		t.Errorf("%d requests", n)
	}
}
