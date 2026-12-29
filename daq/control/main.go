// Command ocldaq-control is the web interface of the DAQ. It shows pages and
// passes on what the user asks for to ocldaq-readout, which has the hardware.
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"
)

func main() {
	listen := flag.String("listen", "127.0.0.1:32021", "address of the web interface")
	readout := flag.String("readout", "http://127.0.0.1:32020", "address of ocldaq-readout")
	online := flag.String("online", "http://127.0.0.1:32022", "address of ocldaq-online, for the histograms")
	logbook := flag.String("logbook", "", "file that describes the logbook in elogNG (see daq/README.md); empty for none")
	storage := flag.String("storage", "", "address of ocldaq-storage, e.g. http://192.168.0.20:32023; empty for none")
	settings := flag.String("settings", "settings", "folder with all versions of the settings")
	flag.Parse()
	if err := run(*listen, *readout, *online, *logbook, *storage, *settings); err != nil {
		fmt.Fprintln(os.Stderr, "Error:", err)
		os.Exit(1)
	}
}

func run(listen, readout, online, logbookFile, storageAddress, settings string) error {
	history, err := OpenHistory(settings)
	if err != nil {
		return err
	}
	var logbook *Logbook
	if logbookFile != "" {
		if logbook, err = OpenLogbook(logbookFile); err != nil {
			return err
		}
	}
	var storage *Storage
	if storageAddress != "" {
		storage = NewStorage(storageAddress)
	}
	app := NewApp(NewReadout(readout), history, NewOnline(online), logbook, storage)

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	listener, err := net.Listen("tcp", listen)
	if err != nil {
		return err
	}
	if address, ok := listener.Addr().(*net.TCPAddr); ok && !address.IP.IsLoopback() {
		log.Print("Warning: there is no login. Everybody who can reach this address can control the DAQ.")
	}
	log.Printf("Web interface: http://%s", listener.Addr())

	go app.WatchSettings(ctx)
	if logbook != nil {
		go logbook.Deliver(ctx)
		go app.WatchRuns(ctx)
	}
	server := &http.Server{Handler: app.Handler(), ReadHeaderTimeout: 10 * time.Second}
	go func() {
		<-ctx.Done()
		timeout, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		_ = server.Shutdown(timeout)
	}()
	if err := server.Serve(listener); !errors.Is(err, http.ErrServerClosed) {
		return err
	}
	return nil
}
