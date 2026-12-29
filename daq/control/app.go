package main

import (
	"bytes"
	"context"
	"embed"
	"encoding/base64"
	"errors"
	"fmt"
	"html/template"
	"io"
	"log"
	"net/http"
	"net/url"
	"slices"
	"strconv"
	"strings"
	"time"
)

//go:embed templates
var templateFiles embed.FS

//go:embed static
var staticFiles embed.FS

// App has the pages of the web interface.
type App struct {
	readout   *Readout
	history   *History
	online    *Online
	logbook   *Logbook // nil if there is none
	storage   *Storage // the same
	rates     *Rates
	templates map[string]*template.Template
}

// Page is what every page needs. Data is for the page itself.
type Page struct {
	Title  string
	Path   string
	Status Status
	Alerts []Alert
	// Of the messages to the logbook.
	Logbook LogbookStatus
	Storage StorageStatus // only for the run page
	Data    any
}

type Alert struct{ Kind, Text string } // Kind: ok, warn or error

const stateOffline = "offline" // no contact with the readout

func NewApp(readout *Readout, history *History, online *Online, logbook *Logbook, storage *Storage, rates *Rates) *App {
	app := &App{readout: readout, history: history, online: online, logbook: logbook, storage: storage, rates: rates, templates: map[string]*template.Template{}}
	for _, name := range []string{"run", "settings", "history", "message", "scope", "histograms", "logbook", "rates"} {
		app.templates[name] = template.Must(template.New("").Funcs(templateFunctions).
			ParseFS(templateFiles, "templates/layout.html", "templates/parts.html", "templates/"+name+".html"))
	}
	return app
}

func (a *App) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /{$}", a.runPage)
	mux.HandleFunc("GET /live", a.live)
	mux.HandleFunc("GET /badge", a.badge)
	mux.HandleFunc("POST /boot", a.boot)
	mux.HandleFunc("POST /run/start", a.startRun)
	mux.HandleFunc("POST /run/stop", a.stopRun)
	mux.HandleFunc("GET /settings", a.firstSettingsPage)
	mux.HandleFunc("GET /settings/{slot}", func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, firstTab(r.PathValue("slot")), http.StatusSeeOther)
	})
	mux.HandleFunc("GET /settings/{slot}/{tab}", a.settingsPage)
	mux.HandleFunc("POST /settings/{slot}/{tab}", a.changeSettings)
	mux.HandleFunc("GET /scope", a.firstScopePage)
	mux.HandleFunc("GET /scope/{slot}/{channel}/{kind}", a.scopePage)
	mux.HandleFunc("GET /scope/{slot}/{channel}/{kind}/data", a.scopeMeasure)
	mux.HandleFunc("POST /scope/{slot}/{channel}/{kind}/{action}", a.scopeAction)
	mux.HandleFunc("GET /rates", a.ratesPage)
	mux.HandleFunc("GET /rates/data", a.ratesData)
	mux.HandleFunc("GET /rates/file", a.ratesFile)
	mux.HandleFunc("GET /rates/modules", a.rateModules)
	mux.HandleFunc("GET /histograms", a.histogramPage)
	mux.HandleFunc("GET /histograms/status", a.histogramStatus)
	mux.HandleFunc("GET /histograms/data", a.histogramData)
	mux.HandleFunc("GET /histograms/file", a.histogramFile)
	mux.HandleFunc("POST /histograms/start-again", a.startHistogramsAgain)
	mux.HandleFunc("POST /histograms/logbook", a.histogramToLogbook)
	mux.HandleFunc("GET /logbook", a.logbookPage)
	mux.HandleFunc("POST /logbook/{name}/{action}", a.logbookAction)
	mux.HandleFunc("GET /history", a.historyPage)
	mux.HandleFunc("GET /history/{name}", a.downloadSettings)
	mux.HandleFunc("POST /history/{name}/use", a.useSettings)
	mux.HandleFunc("POST /history", a.uploadSettings)
	static := http.FileServerFS(staticFiles)
	mux.HandleFunc("GET /static/", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-cache")
		static.ServeHTTP(w, r)
	})

	// Refuses forms sent by other web sites that the user has open.
	protected := http.NewCrossOriginProtection().Handler(mux)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		header := w.Header()
		header.Set("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'; form-action 'self'; base-uri 'none'")
		header.Set("X-Content-Type-Options", "nosniff")
		header.Set("Referrer-Policy", "same-origin")
		r.Body = http.MaxBytesReader(w, r.Body, 10<<20)
		protected.ServeHTTP(w, r)
	})
}

// --- helpers ---

func (a *App) status(ctx context.Context) Status {
	status, err := a.readout.Status(ctx)
	if err != nil {
		return Status{State: stateOffline, Error: sentence(err)}
	}
	if status.Error != "" {
		status.Error = sentence(errors.New(status.Error))
	}
	return status
}

func (a *App) render(w http.ResponseWriter, r *http.Request, code int, name string, page Page) {
	page.Path = r.URL.Path
	page.Logbook = a.logbook.Status()
	page.Alerts = append(takeFlash(w, r), page.Alerts...)
	a.execute(w, code, name, "layout", page)
}

func (a *App) execute(w http.ResponseWriter, code int, name, part string, data any) {
	var out bytes.Buffer // so that an error does not give half a page
	if err := a.templates[name].ExecuteTemplate(&out, part, data); err != nil {
		log.Print(err)
		http.Error(w, "The page could not be made; see the log of ocldaq-control.", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_, _ = out.WriteTo(w)
}

func (a *App) message(w http.ResponseWriter, r *http.Request, code int, title, text string) {
	a.render(w, r, code, "message", Page{Title: title, Status: a.status(r.Context()), Data: text})
}

// done goes to another page, which shows the message.
func done(w http.ResponseWriter, r *http.Request, to string, err error, success string) {
	switch {
	case err != nil:
		setFlash(w, Alert{"error", sentence(err)})
	case success != "":
		setFlash(w, Alert{"ok", success})
	}
	http.Redirect(w, r, to, http.StatusSeeOther)
}

const flashCookie = "ocldaq_message"

func setFlash(w http.ResponseWriter, alert Alert) {
	text := alert.Text
	if len(text) > 1500 { // a cookie can have 4 kB
		text = strings.ToValidUTF8(text[:1500], "") + "…"
	}
	http.SetCookie(w, &http.Cookie{Name: flashCookie, Path: "/", HttpOnly: true, MaxAge: 60,
		SameSite: http.SameSiteLaxMode, Value: alert.Kind + "." + base64.RawURLEncoding.EncodeToString([]byte(text))})
}

func takeFlash(w http.ResponseWriter, r *http.Request) []Alert {
	cookie, err := r.Cookie(flashCookie)
	if err != nil {
		return nil
	}
	http.SetCookie(w, &http.Cookie{Name: flashCookie, Path: "/", HttpOnly: true, MaxAge: -1})
	kind, encoded, _ := strings.Cut(cookie.Value, ".")
	text, err := base64.RawURLEncoding.DecodeString(encoded)
	if err != nil || !slices.Contains([]string{"ok", "warn", "error"}, kind) {
		return nil
	}
	return []Alert{{kind, string(text)}}
}

// sentence makes an error message look like a sentence.
func sentence(err error) string {
	text := err.Error()
	text = strings.ToUpper(text[:1]) + text[1:]
	if !strings.HasSuffix(text, ".") && !strings.HasSuffix(text, "?") {
		text += "."
	}
	return text
}

func describe(changes []ParameterChange) string {
	const shown = 8
	var lines []string
	for i, change := range changes {
		if i == shown {
			lines = append(lines, fmt.Sprintf("and %d more", len(changes)-shown))
			break
		}
		where := fmt.Sprintf("slot %d", change.Slot)
		if change.Channel >= 0 {
			where += fmt.Sprintf(" channel %d", change.Channel)
		}
		p := Parameter{}
		lines = append(lines, fmt.Sprintf("%s: %s is %s, not %s", where, change.Name, p.Text(change.Actual), p.Text(change.Requested)))
	}
	return strings.Join(lines, "; ")
}

const commentAsRead = "As read from the modules"

// WatchSettings saves settings that were changed by others than this program,
// and those that the modules have after booting.
func (a *App) WatchSettings(ctx context.Context) {
	var last uint64
	for {
		if status, err := a.readout.Status(ctx); err == nil && status.State == "ready" && status.SettingsVersion != last {
			a.history.Lock()
			err := a.save(ctx, commentAsRead)
			a.history.Unlock()
			if err == nil {
				last = status.SettingsVersion
			} else {
				log.Print("Could not save the settings: ", err)
			}
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(2 * time.Second):
		}
	}
}

// save stores the settings now in use. The history must be locked.
func (a *App) save(ctx context.Context, comment string) error {
	yaml, err := a.readout.SettingsFile(ctx)
	if err != nil {
		return err
	}
	return a.history.Save(comment, yaml)
}

// --- the run page ---

func (a *App) runPage(w http.ResponseWriter, r *http.Request) {
	status := a.status(r.Context())
	var data struct {
		Runs        []RunSummary
		HasSettings bool
	}
	var alerts []Alert
	if status.State != stateOffline {
		var err error
		if data.Runs, err = a.readout.Runs(r.Context()); err != nil {
			alerts = append(alerts, Alert{"error", sentence(err)})
		}
	}
	newest, err := a.history.Newest()
	if err != nil {
		alerts = append(alerts, Alert{"error", sentence(err)})
	}
	data.HasSettings = newest != ""
	a.render(w, r, http.StatusOK, "run", Page{Title: "Run", Status: status, Alerts: alerts, Storage: a.storage.Status(r.Context()), Data: data})
}

// live gives the part of the run page that is updated every second. If the
// state is another one than the page was made for, the whole page is loaded
// again, because it has other buttons.
func (a *App) live(w http.ResponseWriter, r *http.Request) {
	status := a.status(r.Context())
	if status.State != r.URL.Query().Get("state") {
		w.Header().Set("HX-Refresh", "true")
	}
	a.execute(w, http.StatusOK, "run", "live", Page{Status: status, Storage: a.storage.Status(r.Context())})
}

func (a *App) badge(w http.ResponseWriter, r *http.Request) {
	a.execute(w, http.StatusOK, "run", "badge", a.status(r.Context()))
}

func (a *App) boot(w http.ResponseWriter, r *http.Request) {
	yaml, err := a.history.Newest()
	if err == nil {
		err = a.readout.Boot(r.Context(), yaml)
	}
	done(w, r, "/", err, "")
}

func (a *App) startRun(w http.ResponseWriter, r *http.Request) {
	seconds := 0.0
	if text := strings.TrimSpace(r.FormValue("minutes")); text != "" {
		minutes, err := Parameter{Label: "Minutes"}.Parse(text)
		if err == nil && minutes <= 0 {
			err = errors.New("the length of the run must be more than 0 minutes")
		}
		if err != nil {
			done(w, r, "/", err, "")
			return
		}
		seconds = minutes * 60
	}
	err := a.readout.StartRun(r.Context(), strings.TrimSpace(r.FormValue("name")), strings.TrimSpace(r.FormValue("comment")), seconds)
	done(w, r, "/", err, "")
}

func (a *App) stopRun(w http.ResponseWriter, r *http.Request) {
	done(w, r, "/", a.readout.StopRun(r.Context()), "")
}

// --- the settings pages ---

type settingsData struct {
	Tab      Tab
	Tabs     []Tab
	Module   Module
	Settings ModuleSettings
	Version  uint64
	Channels []int
	Others   []Module   // modules the values can be copied to
	Form     url.Values // what the user sent, if it was refused
}

func (a *App) firstSettingsPage(w http.ResponseWriter, r *http.Request) {
	status := a.status(r.Context())
	if len(status.Modules) == 0 {
		a.message(w, r, http.StatusOK, "Settings", "The settings are shown when the modules have been booted.")
		return
	}
	http.Redirect(w, r, firstTab(strconv.Itoa(status.Modules[0].Slot)), http.StatusSeeOther)
}

func firstTab(slot string) string {
	return "/settings/" + url.PathEscape(slot) + "/" + channelTabs[0].ID
}

// loadSettings gives the data for a settings page, or answers the request and
// returns false.
func (a *App) loadSettings(w http.ResponseWriter, r *http.Request) (Status, Settings, settingsData, bool) {
	status := a.status(r.Context())
	settings, err := a.readout.Settings(r.Context())
	if err != nil {
		a.message(w, r, http.StatusBadGateway, "Settings", sentence(err))
		return status, settings, settingsData{}, false
	}
	slot, _ := strconv.Atoi(r.PathValue("slot"))
	tab, found := findTab(r.PathValue("tab"))
	index := slices.IndexFunc(status.Modules, func(m Module) bool { return m.Slot == slot })
	own := slices.IndexFunc(settings.Modules, func(m ModuleSettings) bool { return m.Slot == slot })
	if !found || index < 0 || own < 0 {
		a.message(w, r, http.StatusNotFound, "Settings", "There is no module in this slot, or the modules have not been booted.")
		return status, settings, settingsData{}, false
	}
	data := settingsData{Tab: tab, Tabs: append(slices.Clone(channelTabs), moduleTab), Module: status.Modules[index],
		Settings: settings.Modules[own], Version: settings.Version}
	for channel := range data.Module.Channels {
		data.Channels = append(data.Channels, channel)
	}
	for _, module := range status.Modules {
		if module.Slot != slot && module.Channels == data.Module.Channels && tab.ID != moduleTab.ID {
			data.Others = append(data.Others, module)
		}
	}
	return status, settings, data, true
}

func (a *App) renderSettings(w http.ResponseWriter, r *http.Request, code int, status Status, data settingsData, alerts ...Alert) {
	a.render(w, r, code, "settings", Page{Title: fmt.Sprintf("Slot %d", data.Module.Slot), Status: status, Alerts: alerts, Data: data})
}

func (a *App) settingsPage(w http.ResponseWriter, r *http.Request) {
	if _, found := findTab(r.PathValue("tab")); !found { // a bookmark from before the pages were changed
		http.Redirect(w, r, firstTab(r.PathValue("slot")), http.StatusSeeOther)
		return
	}
	if status, _, data, ok := a.loadSettings(w, r); ok {
		a.renderSettings(w, r, http.StatusOK, status, data)
	}
}

func (a *App) changeSettings(w http.ResponseWriter, r *http.Request) {
	if err := r.ParseForm(); err != nil {
		a.message(w, r, http.StatusBadRequest, "Settings", sentence(err))
		return
	}
	a.history.Lock()
	defer a.history.Unlock()
	status, settings, data, ok := a.loadSettings(w, r)
	if !ok {
		return
	}
	refuse := func(err error) {
		data.Form = r.PostForm // keep what the user wrote
		// The text in the form was compared with the settings from when the
		// page was made. Keep that version, so that it is not used by mistake.
		data.Version, _ = strconv.ParseUint(r.PostForm.Get("version"), 10, 64)
		a.renderSettings(w, r, http.StatusUnprocessableEntity, status, data, Alert{"error", sentence(err)})
	}
	if r.PostForm.Get("version") != strconv.FormatUint(settings.Version, 10) {
		refuse(errors.New("nothing was changed, because the settings have been changed by someone else in the meantime. Load the page again to see them"))
		return
	}

	compare := data.Tab.ChannelChanges
	if data.Tab.ID == moduleTab.ID {
		compare = data.Tab.ModuleChanges
	}
	wanted := Settings{Version: settings.Version}
	var slots []string
	for _, module := range settings.Modules {
		copied := slices.ContainsFunc(data.Others, func(m Module) bool { return m.Slot == module.Slot }) &&
			slices.Contains(r.PostForm["copy"], strconv.Itoa(module.Slot))
		if module.Slot != data.Module.Slot && !copied {
			continue
		}
		changes, err := compare(r.PostForm, module)
		if err != nil {
			refuse(err)
			return
		}
		if len(changes.Parameters)+len(changes.Channels) > 0 {
			wanted.Modules = append(wanted.Modules, changes)
			slots = append(slots, strconv.Itoa(module.Slot))
		}
	}
	if len(wanted.Modules) == 0 {
		done(w, r, r.URL.Path, nil, "There was nothing to change.")
		return
	}
	// Keep the present settings, in case WatchSettings has not done so yet.
	err := a.save(r.Context(), commentAsRead)
	var rounded []ParameterChange
	if err == nil {
		rounded, err = a.readout.Apply(r.Context(), wanted)
	}
	if err != nil {
		refuse(err)
		return
	}
	comment := strings.TrimSpace(r.PostForm.Get("comment"))
	if comment == "" {
		comment = fmt.Sprintf("%s, slot %s", data.Tab.Title, strings.Join(slots, ", "))
	}
	if err := a.save(r.Context(), comment); err != nil {
		done(w, r, r.URL.Path, fmt.Errorf("the settings are in use, but could not be saved: %w", err), "")
		return
	}
	if len(rounded) > 0 {
		setFlash(w, Alert{"warn", "Saved, but the modules cannot have exactly these values: " + describe(rounded) + "."})
		http.Redirect(w, r, r.URL.Path, http.StatusSeeOther)
		return
	}
	done(w, r, r.URL.Path, nil, "The new settings are in use.")
}

// --- the history page ---

func (a *App) historyPage(w http.ResponseWriter, r *http.Request) {
	files, err := a.history.List()
	page := Page{Title: "History", Status: a.status(r.Context()), Data: files}
	if err != nil {
		page.Alerts = []Alert{{"error", sentence(err)}}
	}
	a.render(w, r, http.StatusOK, "history", page)
}

func (a *App) downloadSettings(w http.ResponseWriter, r *http.Request) {
	name := r.PathValue("name")
	_, yaml, err := a.history.Read(name)
	if err != nil {
		a.message(w, r, http.StatusNotFound, "History", "There is no such version of the settings.")
		return
	}
	w.Header().Set("Content-Type", "application/yaml")
	w.Header().Set("Content-Disposition", `attachment; filename="settings-`+name+`.yml"`)
	_, _ = io.WriteString(w, yaml)
}

func (a *App) useSettings(w http.ResponseWriter, r *http.Request) {
	name := r.PathValue("name")
	comment, yaml, err := a.history.Read(name)
	if err != nil {
		done(w, r, "/history", errors.New("there is no such version of the settings"), "")
		return
	}
	a.use(w, r, yaml, fmt.Sprintf("Back to %s (%s)", name, comment))
}

func (a *App) uploadSettings(w http.ResponseWriter, r *http.Request) {
	file, header, err := r.FormFile("file")
	if err != nil {
		done(w, r, "/history", errors.New("choose a file first"), "")
		return
	}
	defer file.Close()
	yaml, err := io.ReadAll(file)
	if err != nil {
		done(w, r, "/history", err, "")
		return
	}
	a.use(w, r, string(yaml), "From the file "+header.Filename)
}

// use writes a settings file to the modules, or, before they are booted, makes
// it the newest version, which is used for booting.
func (a *App) use(w http.ResponseWriter, r *http.Request, yaml, comment string) {
	a.history.Lock()
	defer a.history.Unlock()
	if a.status(r.Context()).State == "off" {
		done(w, r, "/history", a.history.Save(comment, yaml), "These settings will be used when the modules are booted.")
		return
	}
	err := a.save(r.Context(), commentAsRead) // as in changeSettings
	var rounded []ParameterChange
	if err == nil {
		rounded, err = a.readout.ApplyFile(r.Context(), yaml)
	}
	if err == nil {
		err = a.save(r.Context(), comment)
	}
	if err == nil && len(rounded) > 0 {
		setFlash(w, Alert{"warn", "In use, but the modules cannot have exactly these values: " + describe(rounded) + "."})
		http.Redirect(w, r, "/history", http.StatusSeeOther)
		return
	}
	done(w, r, "/history", err, "The settings are in use.")
}
