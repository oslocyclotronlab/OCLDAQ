package main

import (
	"bytes"
	"cmp"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"mime/multipart"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Logbook writes in a logbook of elogNG. Messages are saved in a folder first,
// and sent from there one at a time and in order. So a run never waits for the
// logbook, and nothing is lost if there is no contact.
type Logbook struct {
	settings LogbookSettings
	token    string
	folder   string // with the folders waiting and refused, and runs.json
	client   http.Client
	wakeUp   chan struct{}

	mu     sync.Mutex
	status LogbookStatus
}

// LogbookSettings is the content of the file given with --logbook.
type LogbookSettings struct {
	Address string `json:"address"` // e.g. https://elog.example.org
	Logbook string `json:"logbook"` // the short name in its address, e.g. ocl
	// File with an API token of elogNG, with the role author. A relative path is
	// relative to the settings file, also for the folder.
	TokenFile string `json:"token_file"`
	Folder    string `json:"folder"` // for messages on their way; default: logbook
	// Given to every entry, for logbooks where some are required.
	Attributes map[string]any `json:"attributes"`
}

type LogbookFile struct {
	Name string
	Data []byte
}

// logbookMessage is saved as message.json, in a folder with the files.
type logbookMessage struct {
	Kind    string    `json:"kind"` // see below
	Key     string    `json:"key"`  // unique; elogNG uses it to not do things twice
	Run     string    `json:"run,omitempty"`
	Subject string    `json:"subject"`
	Body    any       `json:"body"`
	Files   []string  `json:"files,omitempty"`
	Error   string    `json:"error,omitempty"` // why it was refused
	Time    time.Time `json:"time"`
}

const (
	messageRunStart = "run-start" // in elogNG's list of runs
	messageRunStop  = "run-stop"
	messageEntry    = "entry"
)

// LogbookStatus is what the web pages show.
type LogbookStatus struct {
	Address string // of the logbook; "" if there is none
	Waiting int
	Refused []RefusedMessage // by elogNG, for example because an attribute is missing
	Error   string           // why messages have to wait
	Notice  string           // about the list of runs, which is not needed
	Sent    []SentMessage    // newest first, since this program was started
}

type RefusedMessage struct{ Name, Subject, Error string }

type SentMessage struct {
	Subject, Link string
	Time          time.Time
}

// Problems is what to show in the menu, or "".
func (s LogbookStatus) Problems() string {
	if n := len(s.Refused); n > 0 {
		return strconv.Itoa(n) + " refused"
	}
	if s.Error != "" && s.Waiting > 0 {
		return strconv.Itoa(s.Waiting) + " waiting"
	}
	return ""
}

func OpenLogbook(path string) (*Logbook, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	l := &Logbook{client: http.Client{Timeout: 2 * time.Minute}, wakeUp: make(chan struct{}, 1)}
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields() // finds spelling mistakes
	if err := decoder.Decode(&l.settings); err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	address, err := url.Parse(l.settings.Address)
	if err != nil || address.Scheme != "http" && address.Scheme != "https" || address.Host == "" {
		return nil, fmt.Errorf("%s: address must be like https://elog.example.org", path)
	}
	l.settings.Address = strings.TrimSuffix(l.settings.Address, "/")
	if l.settings.Logbook == "" || l.settings.TokenFile == "" {
		return nil, fmt.Errorf("%s: logbook and token_file are needed", path)
	}
	beside := func(name string) string {
		if filepath.IsAbs(name) {
			return name
		}
		return filepath.Join(filepath.Dir(path), name)
	}
	tokenFile := beside(l.settings.TokenFile)
	token, err := os.ReadFile(tokenFile)
	if err != nil {
		return nil, err
	}
	if info, err := os.Stat(tokenFile); err == nil && info.Mode().Perm()&0o077 != 0 {
		log.Printf("Warning: others on this computer can read the token. Run: chmod 600 %s", tokenFile)
	}
	if l.token = strings.TrimSpace(string(token)); l.token == "" {
		return nil, fmt.Errorf("there is no token in %s", tokenFile)
	}
	l.folder = beside(cmp.Or(l.settings.Folder, "logbook"))
	for _, name := range []string{waiting, refused} {
		if err := os.MkdirAll(filepath.Join(l.folder, name), 0o755); err != nil {
			return nil, err
		}
	}
	l.status.Address = l.settings.Address + "/logbooks/" + url.PathEscape(l.settings.Logbook)
	l.count()
	return l, nil
}

// The folders with messages.
const waiting, refused = "waiting", "refused"

func (l *Logbook) list(folder string) (names []string) {
	entries, err := os.ReadDir(filepath.Join(l.folder, folder)) // sorted, so the oldest is first
	if err != nil {
		log.Print("Logbook: ", err)
	}
	for _, entry := range entries {
		if entry.IsDir() && !strings.HasPrefix(entry.Name(), ".") { // those are not finished
			names = append(names, entry.Name())
		}
	}
	return names
}

func (l *Logbook) load(folder, name string) (message logbookMessage, err error) {
	data, err := os.ReadFile(filepath.Join(l.folder, folder, name, "message.json"))
	if err == nil {
		err = json.Unmarshal(data, &message)
	}
	return
}

// count updates the numbers in the status.
func (l *Logbook) count() {
	var list []RefusedMessage
	for _, name := range l.list(refused) {
		message, err := l.load(refused, name)
		if err != nil {
			message.Error = err.Error()
		}
		list = append(list, RefusedMessage{name, message.Subject, message.Error})
	}
	number := len(l.list(waiting))
	l.mu.Lock()
	defer l.mu.Unlock()
	l.status.Waiting, l.status.Refused = number, list
}

// Status can also be used if there is no logbook.
func (l *Logbook) Status() LogbookStatus {
	if l == nil {
		return LogbookStatus{}
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	status := l.status
	status.Sent = slices.Clone(status.Sent)
	return status
}

func (l *Logbook) save(message logbookMessage, files []LogbookFile) error {
	message.Time = time.Now()
	for _, name := range l.list(waiting) { // the same again, after this program was stopped
		if old, err := l.load(waiting, name); err == nil && old.Key == message.Key {
			return nil
		}
	}
	name := message.Time.UTC().Format("20060102-150405.000000000") + "-" + message.Kind
	unfinished := filepath.Join(l.folder, waiting, "."+name)
	if err := os.Mkdir(unfinished, 0o755); err != nil {
		return err
	}
	for i, file := range files {
		message.Files = append(message.Files, file.Name)
		if err := os.WriteFile(filepath.Join(unfinished, strconv.Itoa(i)), file.Data, 0o644); err != nil {
			return err
		}
	}
	data, err := json.MarshalIndent(message, "", "  ")
	if err != nil {
		return err
	}
	if err := os.WriteFile(filepath.Join(unfinished, "message.json"), data, 0o644); err != nil {
		return err
	}
	if err := os.Rename(unfinished, filepath.Join(l.folder, waiting, name)); err != nil {
		return err
	}
	l.count()
	l.wake()
	return nil
}

func (l *Logbook) wake() {
	select {
	case l.wakeUp <- struct{}{}:
	default: // it will look anyway
	}
}

// Write makes an entry. It returns when the entry is saved here.
func (l *Logbook) Write(subject, body string, files []LogbookFile) error {
	key := "ocldaq-" + strconv.FormatInt(time.Now().UnixNano(), 36)
	return l.save(l.entry(key, "", subject, body), files)
}

func (l *Logbook) entry(key, run, subject, body string) logbookMessage {
	content := map[string]any{"subject": shorten(subject, 200), "body": body}
	if len(l.settings.Attributes) > 0 {
		content["attributes"] = l.settings.Attributes
	}
	return logbookMessage{Kind: messageEntry, Key: key, Run: run, Subject: shorten(subject, 200), Body: content}
}

func shorten(text string, length int) string {
	if runes := []rune(text); len(runes) > length {
		return string(runes[:length-1]) + "…"
	}
	return text
}

// --- sending ---

// Deliver sends messages until the context ends.
func (l *Logbook) Deliver(ctx context.Context) {
	for {
		for l.deliverFirst(ctx) {
		}
		select {
		case <-ctx.Done():
			return
		case <-l.wakeUp:
		case <-time.After(15 * time.Second):
		}
	}
}

// deliverFirst returns true if the next message can be tried now.
func (l *Logbook) deliverFirst(ctx context.Context) bool {
	names := l.list(waiting)
	if len(names) == 0 || ctx.Err() != nil {
		return false
	}
	folder := filepath.Join(l.folder, waiting, names[0])
	message, err := l.load(waiting, names[0])
	var link string
	later := false
	if err == nil {
		link, later, err = l.send(ctx, message, folder)
	}
	if later {
		l.mu.Lock()
		l.status.Error = sentence(err)
		l.mu.Unlock()
		return false
	}
	runList := message.Kind != messageEntry
	l.mu.Lock()
	l.status.Error = ""
	switch {
	case err != nil && runList:
		// The entry about the run has all that matters.
		l.status.Notice = fmt.Sprintf("Run %s is not up to date in elogNG's list of runs: %s", message.Run, sentence(err))
	case err == nil && !runList:
		l.status.Sent = slices.Insert(l.status.Sent, 0, SentMessage{message.Subject, link, time.Now()})
		l.status.Sent = l.status.Sent[:min(len(l.status.Sent), 10)]
	case err == nil && message.Kind == messageRunStart:
		l.status.Notice = ""
	}
	l.mu.Unlock()
	if err != nil {
		log.Printf("Logbook: %q was refused: %v", message.Subject, err)
	}
	if err != nil && !runList { // keep it, so that somebody can do something about it
		message.Error = sentence(err)
		if data, e := json.MarshalIndent(message, "", "  "); e == nil && message.Kind != "" {
			_ = os.WriteFile(filepath.Join(folder, "message.json"), data, 0o644)
		}
		err = os.Rename(folder, filepath.Join(l.folder, refused, names[0]))
	} else {
		err = os.RemoveAll(folder)
	}
	l.count()
	if err != nil {
		log.Print("Logbook: ", err)
		return false
	}
	return true
}

// send returns later = true if it could work at another time.
func (l *Logbook) send(ctx context.Context, message logbookMessage, folder string) (link string, later bool, err error) {
	logbook := "/api/v1/logbooks/" + url.PathEscape(l.settings.Logbook)
	method, path := http.MethodPost, logbook+"/entries"
	switch message.Kind {
	case messageRunStart:
		path = logbook + "/runs"
	case messageRunStop:
		method, path = http.MethodPatch, logbook+"/runs/"+url.PathEscape(message.Run)
	}
	if message.Kind != messageEntry {
		if on, err := l.hasRunList(ctx); err != nil || !on {
			return "", err != nil, err
		}
	}
	body, err := json.Marshal(message.Body)
	if err != nil {
		return "", false, err
	}
	contentType := "application/json"
	if len(message.Files) > 0 {
		if body, contentType, err = multipartBody(body, message.Files, folder); err != nil {
			return "", false, err
		}
	}
	code, answer, err := l.request(ctx, method, path, contentType, message.Key, body)
	if err != nil {
		return "", true, fmt.Errorf("no contact with the logbook: %w", err)
	}
	var result struct {
		ID     int64
		Detail string
		Field  string
	}
	_ = json.Unmarshal(answer, &result)
	if code >= 200 && code < 300 {
		if result.ID > 0 && message.Kind == messageEntry {
			link = l.settings.Address + "/entries/" + strconv.FormatInt(result.ID, 10)
		}
		return link, false, nil
	}
	err = errors.New(cmp.Or(result.Detail, "elogNG answered "+strconv.Itoa(code)+" "+http.StatusText(code)))
	if result.Field != "" {
		err = fmt.Errorf("%s: %w", result.Field, err)
	}
	switch {
	case code == http.StatusUnauthorized:
		return "", true, fmt.Errorf("elogNG does not accept the token: %w", err)
	case code == http.StatusForbidden:
		return "", true, fmt.Errorf("the token is not allowed to write in this logbook: %w", err)
	case code == http.StatusNotFound && message.Kind == messageEntry:
		return "", true, l.noLogbook()
	case code == http.StatusConflict && message.Kind == messageRunStart:
		return "", false, nil // somebody has written it in the list already
	case code == http.StatusRequestTimeout, code == http.StatusTooManyRequests, code >= 500, code < 400:
		return "", true, err
	}
	return "", false, err
}

func (l *Logbook) noLogbook() error {
	return fmt.Errorf("elogNG has no logbook %s that the token can use", l.settings.Logbook)
}

// hasRunList tells if the list of runs is turned on in the logbook.
func (l *Logbook) hasRunList(ctx context.Context) (bool, error) {
	code, answer, err := l.request(ctx, http.MethodGet, "/api/v1/logbooks/"+url.PathEscape(l.settings.Logbook), "", "", nil)
	switch {
	case err != nil:
		return false, fmt.Errorf("no contact with the logbook: %w", err)
	case code == http.StatusUnauthorized:
		return false, errors.New("elogNG does not accept the token")
	case code == http.StatusNotFound:
		return false, l.noLogbook()
	case code != http.StatusOK:
		return false, fmt.Errorf("elogNG answered %d %s", code, http.StatusText(code))
	}
	var logbook struct {
		Settings struct {
			RunsEnabled bool `json:"runs_enabled"`
		}
	}
	err = json.Unmarshal(answer, &logbook)
	return logbook.Settings.RunsEnabled, err
}

func (l *Logbook) request(ctx context.Context, method, path, contentType, key string, body []byte) (int, []byte, error) {
	request, err := http.NewRequestWithContext(ctx, method, l.settings.Address+path, bytes.NewReader(body))
	if err != nil {
		return 0, nil, err
	}
	request.Header.Set("Authorization", "Bearer "+l.token)
	if contentType != "" {
		request.Header.Set("Content-Type", contentType)
	}
	if key != "" {
		request.Header.Set("Idempotency-Key", key)
	}
	response, err := l.client.Do(request)
	if err != nil {
		var problem *url.Error
		if errors.As(err, &problem) { // the address is on the page already
			err = problem.Err
		}
		return 0, nil, err
	}
	defer response.Body.Close()
	answer, err := io.ReadAll(io.LimitReader(response.Body, 1<<20))
	return response.StatusCode, answer, err
}

func multipartBody(entry []byte, files []string, folder string) ([]byte, string, error) {
	var out bytes.Buffer
	form := multipart.NewWriter(&out)
	header := map[string][]string{
		"Content-Disposition": {`form-data; name="entry"`}, "Content-Type": {"application/json"}}
	part, err := form.CreatePart(header)
	if err != nil {
		return nil, "", err
	}
	_, _ = part.Write(entry) // a buffer takes everything
	for i, name := range files {
		data, err := os.ReadFile(filepath.Join(folder, strconv.Itoa(i)))
		if err != nil {
			return nil, "", err
		}
		if part, err = form.CreateFormFile("files", name); err != nil {
			return nil, "", err
		}
		_, _ = part.Write(data)
	}
	err = form.Close()
	return out.Bytes(), form.FormDataContentType(), err
}

// --- runs ---

// reportedRuns is in runs.json: what the logbook knows about the runs.
type reportedRuns struct {
	Since time.Time       `json:"since"` // earlier runs are not reported
	Runs  map[string]bool `json:"runs"`  // true if it has also been reported that the run ended
}

func (l *Logbook) reported() (known reportedRuns, err error) {
	known = reportedRuns{Since: time.Now(), Runs: map[string]bool{}}
	data, err := os.ReadFile(filepath.Join(l.folder, "runs.json"))
	if errors.Is(err, os.ErrNotExist) {
		return known, l.saveReported(known)
	}
	if err == nil {
		err = json.Unmarshal(data, &known)
	}
	return known, err
}

func (l *Logbook) saveReported(known reportedRuns) error {
	data, err := json.MarshalIndent(known, "", "  ")
	if err != nil {
		return err
	}
	path := filepath.Join(l.folder, "runs.json")
	if err := os.WriteFile(path+".tmp", data, 0o644); err != nil {
		return err
	}
	return os.Rename(path+".tmp", path)
}

// WatchRuns tells the logbook about runs. It looks at the files of the runs, so
// it does not matter who starts and stops them, or if this program was not
// running at the time.
func (a *App) WatchRuns(ctx context.Context) {
	seen := ""
	var looked time.Time
	for {
		status, err := a.readout.Status(ctx)
		// Measuring energies and so on is not interesting, but it does no harm.
		if now := status.Run.Name + " " + status.State; err == nil && (now != seen || time.Since(looked) > time.Minute) {
			if err := a.reportRuns(ctx); err != nil {
				log.Print("Logbook: ", err)
			} else {
				seen, looked = now, time.Now()
			}
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(time.Second):
		}
	}
}

func (a *App) reportRuns(ctx context.Context) error {
	runs, err := a.readout.Runs(ctx)
	if err != nil {
		return err
	}
	known, err := a.logbook.reported()
	if err != nil {
		return err
	}
	slices.SortFunc(runs, func(a, b RunSummary) int { return a.Start.Compare(b.Start) })
	for _, run := range runs {
		id := run.Name + " " + run.Start.Format(time.RFC3339) // names can be used again
		ended, started := known.Runs[id]
		active := run.State == "running"
		if ended || started && active || !started && !active && run.Start.Before(known.Since.Truncate(time.Second)) {
			continue
		}
		if !started {
			if err := a.logbook.save(runStarted(run), nil); err != nil {
				return err
			}
		}
		if !active {
			if err := a.reportEnd(ctx, run); err != nil {
				return err
			}
		}
		known.Runs[id] = !active
		if err := a.logbook.saveReported(known); err != nil {
			return err
		}
	}
	return nil
}

func runKey(run RunSummary, what string) string {
	return fmt.Sprintf("ocldaq-%s-%s-%d", what, run.Name, run.Start.Unix())
}

func runStarted(run RunSummary) logbookMessage {
	return logbookMessage{Kind: messageRunStart, Key: runKey(run, "start"), Run: run.Name, Subject: "Run " + run.Name + " started",
		Body: map[string]any{"name": run.Name, "title": run.Comment, "started_at": run.Start}}
}

func (a *App) reportEnd(ctx context.Context, run RunSummary) error {
	state := "finished"
	if run.State != "finished" {
		state = "aborted"
	}
	change := map[string]any{"state": state}
	if !run.Stop.IsZero() {
		change["stopped_at"] = run.Stop
	}
	err := a.logbook.save(logbookMessage{Kind: messageRunStop, Key: runKey(run, "stop"), Run: run.Name,
		Subject: "Run " + run.Name + " stopped", Body: change}, nil)
	if err != nil {
		return err
	}
	var files []LogbookFile
	if data, err := a.readout.RunFile(ctx, run.Name); err == nil {
		files = []LogbookFile{{run.Name + ".yml", data}}
	} else {
		log.Print("Logbook: no YAML file with the entry: ", err)
	}
	subject := "Run " + run.Name + " " + run.State
	if run.Comment != "" {
		subject += ": " + run.Comment
	}
	return a.logbook.save(a.logbook.entry(runKey(run, "entry"), run.Name, subject, describeRun(run)), files)
}

var markdownSigns = regexp.MustCompile("[\\\\`*_{}\\[\\]<>#|$~]")

// plain gives text that looks the same in Markdown.
func plain(text string) string {
	return markdownSigns.ReplaceAllString(strings.Join(strings.Fields(text), " "), `\$0`)
}

func describeRun(run RunSummary) string {
	var text strings.Builder
	line := func(format string, values ...any) { fmt.Fprintf(&text, format+"\n", values...) }
	if run.Comment != "" {
		line("%s\n", plain(run.Comment))
	}
	switch {
	case run.State == "interrupted":
		line("**The readout or its computer stopped during this run.** Data may be missing at the end.\n")
	case run.Error != "":
		line("**The run ended because of an error:** %s\n", plain(run.Error))
	}
	line("| run:%s | |\n|---|---|", run.Name)
	line("| Start | %s |", run.Start.Local().Format("2 Jan 2006 15:04:05"))
	if !run.Stop.IsZero() {
		line("| Stop | %s |", run.Stop.Local().Format("2 Jan 2006 15:04:05"))
		line("| Time | %s |", formatDuration(run.Stop.Sub(run.Start).Seconds()))
		line("| Events | %s |", formatCount(run.Events))
	}
	line("| Data | %s |", formatBytes(run.Bytes))
	if run.LateEvents > 0 {
		line("| Events that are not in time order | %s |", formatCount(run.LateEvents))
	}
	if run.BadWords > 0 {
		line("| Words that were not valid data | %s |", formatCount(run.BadWords))
	}
	line("\nThe YAML file has all settings and the rates of every channel.")
	return text.String()
}

// --- the page ---

func (a *App) logbookPage(w http.ResponseWriter, r *http.Request) {
	a.render(w, r, http.StatusOK, "logbook", Page{Title: "Logbook", Status: a.status(r.Context())})
}

// logbookAction is for messages that were refused.
func (a *App) logbookAction(w http.ResponseWriter, r *http.Request) {
	if a.logbook == nil || !slices.Contains(a.logbook.list(refused), r.PathValue("name")) {
		done(w, r, "/logbook", errors.New("there is no such message any more"), "")
		return
	}
	folder := filepath.Join(a.logbook.folder, refused, r.PathValue("name"))
	switch r.PathValue("action") {
	case "again":
		err := os.Rename(folder, filepath.Join(a.logbook.folder, waiting, r.PathValue("name")))
		a.logbook.count()
		a.logbook.wake()
		done(w, r, "/logbook", err, "It will be tried again now.")
	case "delete":
		err := os.RemoveAll(folder)
		a.logbook.count()
		done(w, r, "/logbook", err, "The message was deleted.")
	default:
		a.message(w, r, http.StatusNotFound, "Logbook", "There is no such action.")
	}
}
