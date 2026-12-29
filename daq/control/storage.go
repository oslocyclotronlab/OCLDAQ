package main

import (
	"context"
	"errors"
	"time"
)

// Storage talks to ocldaq-storage, which copies the runs to another computer.
// The interface is described in daq/storage/storage_api.h.
type Storage struct{ service Readout }

type StorageStatus struct {
	Used           bool   // false if there is no --storage
	Offline        string // why there is no contact, or ""
	Connected      bool   // to the readout
	Error          string
	Directory      string
	DiskFreeBytes  uint64  `json:"disk_free_bytes"`
	BytesPerSecond float64 `json:"bytes_per_second"`
	Runs           []StoredRun
}

type StoredRun struct {
	Name     string
	Bytes    uint64
	Copied   uint64
	Complete bool
	Error    string
}

func NewStorage(address string) *Storage { return &Storage{*NewReadout(address)} }

// Status can also be used if there is no storage.
func (s *Storage) Status(ctx context.Context) (status StorageStatus) {
	if s == nil {
		return
	}
	// The run page waits for this, also if the other computer is turned off.
	ctx, cancel := context.WithTimeout(ctx, 500*time.Millisecond)
	defer cancel()
	err := s.service.get(ctx, "/api/status", &status)
	status.Used = true
	if errors.Is(err, ErrOffline) {
		err = errors.New("no contact with ocldaq-storage")
	}
	if err != nil {
		status.Offline = sentence(err)
	}
	return
}

// Waiting is how much is only on the disk of the readout.
func (s StorageStatus) Waiting() (bytes uint64) {
	for _, run := range s.Runs {
		if run.Bytes > run.Copied {
			bytes += run.Bytes - run.Copied
		}
	}
	return
}

func (s StorageStatus) Problems() (runs []StoredRun) {
	for _, run := range s.Runs {
		if run.Error != "" {
			runs = append(runs, run)
		}
	}
	return
}

// State is for the list of runs. It is empty if it is not known.
func (s StorageStatus) State(name string) string {
	for _, run := range s.Runs {
		switch {
		case run.Name != name:
		case run.Error != "":
			return "problem"
		case run.Complete:
			return "copied"
		case s.Offline == "" && s.Error == "":
			return "copying"
		default:
			return "waiting"
		}
	}
	return ""
}
