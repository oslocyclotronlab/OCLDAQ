package main

import (
	"cmp"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"net/http"
	"net/url"
	"slices"
	"strconv"
	"strings"
)

// Online talks to ocldaq-online, which has the histograms. The interface is
// described in daq/online/online_api.h, and is like that of the readout.
type Online struct{ service Readout }

type OnlineStatus struct {
	Offline     string // why there is no contact, or ""
	Connected   bool   // to the readout
	Error       string
	Run         string
	Running     bool
	Hits        uint64
	IgnoredHits uint64 `json:"ignored_hits"`
	DataBytes   uint64 `json:"data_bytes"`
	MissedBytes uint64 `json:"missed_bytes"`
	LostBytes   uint64 `json:"lost_bytes"`
	Warnings    []string
}

type Axis struct {
	Title    string
	Bins     int
	From, To float64
}

type Histogram struct {
	ID      string
	Title   string
	X       Axis
	Y       *Axis // nil if there is only one dimension
	Entries uint64
}

func NewOnline(address string) *Online { return &Online{*NewReadout(address)} }

var errOnlineOffline = errors.New("ocldaq-online is not running, so there are no histograms")

func (o *Online) get(ctx context.Context, path string, result any) error {
	err := o.service.get(ctx, path, result)
	if errors.Is(err, ErrOffline) {
		return errOnlineOffline
	}
	return err
}

func (o *Online) Status(ctx context.Context) (status OnlineStatus) {
	if err := o.get(ctx, "/api/status", &status); err != nil {
		status.Offline = sentence(err)
	}
	return
}

func (o *Online) Histograms(ctx context.Context) (list []Histogram, err error) {
	err = o.get(ctx, "/api/histograms", &list)
	return
}

func (o *Online) RootFile(ctx context.Context) ([]byte, error) {
	return o.service.do(ctx, http.MethodGet, "/api/histograms.root", nil)
}

// Following gives how much of the data was sorted, in percent.
func (s OnlineStatus) Following() string {
	if s.LostBytes == 0 || s.DataBytes == s.MissedBytes {
		return "100"
	}
	part := 100 * (1 - float64(s.LostBytes)/float64(s.DataBytes-s.MissedBytes))
	return strconv.FormatFloat(min(part, 99.9), 'f', 1, 64)
}

// Name is the last part of the ID, without the folder.
func (h Histogram) Name() string { return h.ID[strings.LastIndexByte(h.ID, '/')+1:] }

// Rows are the detectors on the y axis, if that is what is there.
func (h Histogram) Rows() []int {
	if h.Y == nil || !strings.HasSuffix(h.Y.Title, " ID") && h.Y.Title != "Ring #" || h.Y.Bins > 256 {
		return nil
	}
	rows := make([]int, h.Y.Bins)
	for i := range rows {
		rows[i] = i
	}
	return rows
}

type histogramGroup struct {
	Title      string
	Histograms []Histogram
	Open       bool
	Entries    uint64
}

type histogramPage struct {
	Online     OnlineStatus
	Groups     []histogramGroup
	Selected   *Histogram
	HasLogbook bool
}

// The particle histograms of XIA2tree are not in folders, and there are many.
func groupOf(h Histogram) string {
	if slash := strings.LastIndexByte(h.ID, '/'); slash >= 0 {
		return h.ID[:slash]
	}
	switch {
	case strings.HasPrefix(h.ID, "ede_spectra_raw"):
		return "ΔE–E, uncalibrated"
	case strings.HasPrefix(h.ID, "ede_spectra"):
		return "ΔE–E"
	}
	return "particles"
}

func groupHistograms(list []Histogram, selected string) (groups []histogramGroup) {
	for _, h := range list {
		title := groupOf(h)
		i := slices.IndexFunc(groups, func(g histogramGroup) bool { return g.Title == title })
		if i < 0 {
			i = len(groups)
			groups = append(groups, histogramGroup{Title: title})
		}
		groups[i].Histograms = append(groups[i].Histograms, h)
		groups[i].Entries += h.Entries
		groups[i].Open = groups[i].Open || h.ID == selected
	}
	// What is most useful during a run goes first.
	order := func(g histogramGroup) int {
		return slices.IndexFunc([]string{"singles", "coincidence", "particles", "ΔE–E", ""},
			func(start string) bool { return strings.HasPrefix(g.Title, start) })
	}
	slices.SortStableFunc(groups, func(a, b histogramGroup) int {
		return cmp.Or(cmp.Compare(order(a), order(b)), cmp.Compare(a.Title, b.Title))
	})
	return groups
}

func (a *App) histogramPage(w http.ResponseWriter, r *http.Request) {
	data := histogramPage{Online: a.online.Status(r.Context()), HasLogbook: a.logbook != nil}
	page := Page{Title: "Histograms", Status: a.status(r.Context())}
	list, err := a.online.Histograms(r.Context())
	if err != nil && data.Online.Offline == "" {
		page.Alerts = append(page.Alerts, Alert{"error", sentence(err)})
	}
	wanted := r.URL.Query().Get("id")
	for _, choose := range []func(Histogram) bool{
		func(h Histogram) bool { return h.ID == wanted },
		func(h Histogram) bool {
			return strings.HasPrefix(h.ID, "singles/") && strings.HasPrefix(h.Name(), "energy_cal_") && h.Entries > 0
		},
		func(h Histogram) bool { return true },
	} {
		if i := slices.IndexFunc(list, choose); i >= 0 {
			data.Selected = &list[i]
			break
		}
	}
	if data.Selected != nil {
		data.Groups = groupHistograms(list, data.Selected.ID)
		page.Title = data.Selected.Name()
		if wanted != "" && wanted != data.Selected.ID {
			page.Alerts = append(page.Alerts, Alert{"warn", "There is no histogram " + wanted + "."})
		}
	}
	page.Data = data
	a.render(w, r, http.StatusOK, "histograms", page)
}

// histogramStatus gives the part of the page that says how the sort goes. The
// whole page is loaded again when the first histograms arrive.
func (a *App) histogramStatus(w http.ResponseWriter, r *http.Request) {
	status := a.online.Status(r.Context())
	if r.URL.Query().Get("empty") == "yes" && status.Run != "" && status.Error == "" {
		w.Header().Set("HX-Refresh", "true")
	}
	a.execute(w, http.StatusOK, "histograms", "online-status", histogramPage{Online: status, Selected: selectedIf(r)})
}

func selectedIf(r *http.Request) *Histogram {
	if r.URL.Query().Get("empty") == "yes" {
		return nil
	}
	return &Histogram{}
}

func (a *App) histogramData(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	data, err := a.online.service.do(r.Context(), http.MethodGet, "/api/histogram?"+r.URL.Query().Encode(), nil)
	if errors.Is(err, ErrOffline) {
		err = errOnlineOffline
	}
	if err != nil {
		w.WriteHeader(http.StatusConflict)
		_ = json.NewEncoder(w).Encode(map[string]string{"error": sentence(err)})
		return
	}
	_, _ = w.Write(data)
}

// rootFileName gives a name that tells where the histograms are from.
func rootFileName(status OnlineStatus) string {
	return cmp.Or(status.Run, "histograms") + "-online.root"
}

func (a *App) histogramFile(w http.ResponseWriter, r *http.Request) {
	name := rootFileName(a.online.Status(r.Context()))
	data, err := a.online.RootFile(r.Context())
	if err != nil {
		done(w, r, "/histograms", err, "")
		return
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Disposition", mime.FormatMediaType("attachment", map[string]string{"filename": name}))
	_, _ = w.Write(data)
}

func (a *App) startHistogramsAgain(w http.ResponseWriter, r *http.Request) {
	_, err := a.online.service.do(r.Context(), http.MethodPost, "/api/start-again", struct{}{})
	done(w, r, "/histograms?id="+url.QueryEscape(r.FormValue("id")), err, "The histograms start from zero, with the calibration file as it is now.")
}

// histogramToLogbook is called by histograms.js, with the plot as a picture.
func (a *App) histogramToLogbook(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	answer := func(code int, name, text string) {
		w.WriteHeader(code)
		_ = json.NewEncoder(w).Encode(map[string]string{name: text})
	}
	if a.logbook == nil {
		answer(http.StatusConflict, "error", "There is no logbook. See the logbook page.")
		return
	}
	file, _, err := r.FormFile("picture")
	if err != nil {
		answer(http.StatusBadRequest, "error", "The picture is missing.")
		return
	}
	defer file.Close()
	picture, err := io.ReadAll(file)
	if err != nil {
		answer(http.StatusBadRequest, "error", sentence(err))
		return
	}
	status := a.online.Status(r.Context())
	id := r.FormValue("id")
	name := Histogram{ID: id}.Name()
	files := []LogbookFile{{name + ".png", picture}}
	if r.FormValue("root") != "" {
		data, err := a.online.RootFile(r.Context())
		if err != nil {
			answer(http.StatusConflict, "error", sentence(err))
			return
		}
		files = append(files, LogbookFile{rootFileName(status), data})
	}
	var body strings.Builder
	if comment := strings.TrimSpace(r.FormValue("comment")); comment != "" {
		fmt.Fprintf(&body, "%s\n\n", comment)
	}
	fmt.Fprintf(&body, "Histogram `%s`", strings.ReplaceAll(id, "`", ""))
	if status.Run != "" {
		fmt.Fprintf(&body, " of run:%s", status.Run)
		if status.Running {
			body.WriteString(", while the run was in progress")
		}
	}
	body.WriteString(".\n")
	for _, line := range r.Form["fit"] {
		fmt.Fprintf(&body, "- %s\n", line)
	}
	if err := a.logbook.Write("Histogram "+name, body.String(), files); err != nil {
		answer(http.StatusInternalServerError, "error", sentence(err))
		return
	}
	answer(http.StatusOK, "text", "Given to the logbook.")
}
