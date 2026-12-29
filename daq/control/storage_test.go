package main

import (
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestStorageStatus(t *testing.T) {
	status := StorageStatus{Runs: []StoredRun{
		{Name: "a", Bytes: 10, Copied: 10, Complete: true},
		{Name: "b", Bytes: 10, Copied: 4},
		{Name: "c", Bytes: 5, Error: "bad"}}}
	if status.Waiting() != 11 || len(status.Problems()) != 1 {
		t.Errorf("%d bytes waiting, problems %v", status.Waiting(), status.Problems())
	}
	for name, want := range map[string]string{"a": "copied", "b": "copying", "c": "problem", "d": ""} {
		if got := status.State(name); got != want {
			t.Errorf("%s is %q, want %q", name, got, want)
		}
	}
	status.Error = "the disk is full"
	if got := status.State("b"); got != "waiting" {
		t.Errorf("b is %q", got)
	}
}

func TestRunsAreCopied(t *testing.T) {
	storage := os.Getenv("OCLDAQ_STORAGE")
	if storage == "" {
		t.Skip("set OCLDAQ_STORAGE to the ocldaq-storage program to run this test")
	}
	b := start(t)
	if strings.Contains(b.get("/"), "Storage") {
		t.Error("there is no storage, but it is on the page")
	}
	address, folder := freeAddress(t), t.TempDir()
	b.app.storage = NewStorage("http://" + address)
	b.contains(b.get("/"), "No contact with ocldaq-storage")

	program(t, storage, "--readout", b.app.readout.address, "--listen", address, "--output", folder)
	b.post("/boot", nil)
	b.waitFor("ready")
	b.post("/run/start", url.Values{"name": {"to-storage"}, "minutes": {"0.01"}})
	var page string
	for range 200 {
		if page = b.get("/"); strings.Contains(page, ">copied<") {
			break
		}
		time.Sleep(50 * time.Millisecond)
	}
	b.contains(page, ">copied<")
	b.contains(page, folder)
	for _, name := range []string{"to-storage.data", "to-storage.yml", "to-storage.sha256"} {
		if _, err := os.Stat(filepath.Join(folder, "to-storage", name)); err != nil {
			t.Error(err)
		}
	}
}
