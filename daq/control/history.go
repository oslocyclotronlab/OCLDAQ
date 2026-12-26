package main

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"sync"
	"time"
)

// History keeps every version of the settings as a file that ocldaq-readout can
// use: <date>-<time>.yml, with "# comment" in the first line. The newest one is
// used when the modules are booted.
type History struct {
	folder string
	// Held from before a change of the settings until it is saved, so that it
	// is saved once, with the right comment.
	sync.Mutex
}

type SettingsFile struct {
	Name    string // without .yml
	Time    time.Time
	Comment string
}

const timeInName = "20060102-150405"

var validName = regexp.MustCompile(`^\d{8}-\d{6}(-\d+)?$`)

func OpenHistory(folder string) (*History, error) {
	if err := os.MkdirAll(folder, 0o755); err != nil {
		return nil, err
	}
	return &History{folder: folder}, nil
}

func (h *History) path(name string) string { return filepath.Join(h.folder, name+".yml") }

// List gives all versions, newest first.
func (h *History) List() ([]SettingsFile, error) {
	entries, err := os.ReadDir(h.folder)
	if err != nil {
		return nil, err
	}
	var files []SettingsFile
	for _, entry := range entries {
		name, isYAML := strings.CutSuffix(entry.Name(), ".yml")
		if !isYAML || !validName.MatchString(name) {
			continue
		}
		comment, _, err := h.Read(name)
		if err != nil {
			return nil, err
		}
		saved, _ := time.ParseInLocation(timeInName, name[:len(timeInName)], time.Local)
		files = append(files, SettingsFile{name, saved, comment})
	}
	slices.SortFunc(files, func(a, b SettingsFile) int {
		if order := b.Time.Compare(a.Time); order != 0 {
			return order
		}
		return len(b.Name)*1000 - len(a.Name)*1000 + strings.Compare(b.Name, a.Name)
	})
	return files, nil
}

// Read gives the comment and the settings of one version.
func (h *History) Read(name string) (comment, yaml string, err error) {
	if !validName.MatchString(name) {
		return "", "", errors.New("there is no such version of the settings")
	}
	data, err := os.ReadFile(h.path(name))
	if err != nil {
		return "", "", err
	}
	yaml = string(data)
	if rest, found := strings.CutPrefix(yaml, "# "); found {
		comment, yaml, _ = strings.Cut(rest, "\n")
	}
	return comment, yaml, nil
}

// Newest gives the settings that were saved last, or "" if there are none.
func (h *History) Newest() (string, error) {
	files, err := h.List()
	if err != nil || len(files) == 0 {
		return "", err
	}
	_, yaml, err := h.Read(files[0].Name)
	return yaml, err
}

// Save adds a version, unless it is the same as the newest one.
func (h *History) Save(comment, yaml string) error {
	newest, err := h.Newest()
	if err != nil || newest == yaml {
		return err
	}
	comment = strings.Join(strings.Fields(comment), " ") // one line
	content := "# " + comment + "\n" + yaml

	stamp := time.Now().Format(timeInName)
	name := stamp
	for n := 2; ; n++ {
		if _, err := os.Stat(h.path(name)); errors.Is(err, os.ErrNotExist) {
			break
		}
		name = fmt.Sprintf("%s-%d", stamp, n) // two in one second
	}
	// In two steps, so that there is never half a file.
	temporary := h.path(name) + ".tmp"
	if err := os.WriteFile(temporary, []byte(content), 0o644); err != nil {
		return err
	}
	return os.Rename(temporary, h.path(name))
}
