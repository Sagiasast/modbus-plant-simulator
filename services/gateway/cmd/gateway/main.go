// The gateway: everything that is not the controller reaches the line
// through it.
//
// It reads the plant over Modbus TCP, keeps the recent history, and serves it
// as REST and WebSocket to the dashboard and the test scenarios. It can serve
// the dashboard's files too, so that one address is the whole system. The only
// thing it writes to the plant is the recipe of the line: the setpoints, which
// the plant keeps for the controller, the foam, and the panel its saw cuts.
// It never writes a command and never grants a step. To
// inject a fault it runs a proxy that the controller connects through, and
// breaks that link on request.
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
	"path/filepath"
	"sync"
	"syscall"
	"time"

	"panel-line-sim/gateway/internal/api"
	"panel-line-sim/gateway/internal/modbus"
	"panel-line-sim/gateway/internal/plant"
	"panel-line-sim/gateway/internal/poller"
	"panel-line-sim/gateway/internal/proxy"
	"panel-line-sim/gateway/internal/registers"
	"panel-line-sim/gateway/internal/telemetry"
)

func main() {
	plantAddr := flag.String("plant", "127.0.0.1:1502", "host:port of the plant's Modbus TCP server")
	listen := flag.String("listen", ":8080", "address for REST and WebSocket")
	proxyAddr := flag.String("proxy", ":1503", "address the controller connects through, empty for no proxy")
	interval := flag.Duration("poll", 200*time.Millisecond, "time between two reads of the plant")
	history := flag.Int("history", 36000, "samples kept in memory")
	csvPath := flag.String("csv", "", "file to record every sample to, empty for none")
	webDir := flag.String("web", "", "folder of the dashboard's files to serve at /, empty for none")
	flag.Parse()

	logger := log.New(os.Stdout, "gateway: ", 0)
	if err := run(logger, *plantAddr, *listen, *proxyAddr, *csvPath, *webDir, *interval, *history); err != nil {
		logger.Printf("%v", err)
		os.Exit(1)
	}
}

func run(logger *log.Logger, plantAddr, listen, proxyAddr, csvPath, webDir string, interval time.Duration, history int) error {
	if interval <= 0 || history < 1 {
		return errors.New("-poll and -history must be positive")
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	store := telemetry.NewStore(history)
	server := &api.Server{Store: store}
	// A connection of its own for each change: they are rare, and it can
	// write the setpoint registers and nothing else.
	server.SetSetpoints = func(setpoints plant.Setpoints) error {
		values := setpoints.Registers()
		client, err := modbus.DialWriter(plantAddr, 2*time.Second,
			registers.HoldingSetpointLineSpeed, uint16(len(values)))
		if err != nil {
			return err
		}
		defer client.Close()
		return client.WriteHolding(registers.HoldingSetpointLineSpeed, values)
	}

	if webDir != "" {
		if _, err := os.Stat(filepath.Join(webDir, "index.html")); err != nil {
			return fmt.Errorf("-web: no dashboard in %s, build it first: %w", webDir, err)
		}
		server.WebDir = webDir
		logger.Printf("dashboard from %s", webDir)
	}

	// The same for the foam: its own connection, and that one register.
	server.SetFoam = func(foam plant.Foam) error {
		value, err := foam.Register()
		if err != nil {
			return err
		}
		client, err := modbus.DialWriter(plantAddr, 2*time.Second, registers.HoldingFoam, 1)
		if err != nil {
			return err
		}
		defer client.Close()
		return client.WriteHolding(registers.HoldingFoam, []uint16{value})
	}
	// And for the panel the saw cuts: its two registers, in one write.
	server.SetPanel = func(spec plant.PanelSpec) error {
		values := spec.Registers()
		client, err := modbus.DialWriter(plantAddr, 2*time.Second,
			registers.HoldingPanelLength, uint16(len(values)))
		if err != nil {
			return err
		}
		defer client.Close()
		return client.WriteHolding(registers.HoldingPanelLength, values)
	}

	var recorder *telemetry.Recorder
	if csvPath != "" {
		file, err := os.Create(csvPath)
		if err != nil {
			return fmt.Errorf("cannot record: %w", err)
		}
		defer file.Close()
		recorder = telemetry.NewRecorder(file)
		logger.Printf("recording to %s", csvPath)
	}

	if proxyAddr != "" {
		p, err := proxy.Listen(proxyAddr, plantAddr, 2*time.Second)
		if err != nil {
			return fmt.Errorf("proxy: %w", err)
		}
		defer p.Close()
		server.Proxy = p
		logger.Printf("proxy on %s, forwarding to the plant at %s", p.Addr(), plantAddr)
	}

	listener, err := net.Listen("tcp", listen)
	if err != nil {
		return fmt.Errorf("http: %w", err)
	}
	httpServer := &http.Server{Handler: server.Handler(), ReadHeaderTimeout: 5 * time.Second}
	logger.Printf("http on %s", listener.Addr())

	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		(&poller.Poller{
			Addr:     plantAddr,
			Interval: interval,
			Timeout:  2 * time.Second,
			Store:    store,
			Recorder: recorder,
			Logf:     logger.Printf,
		}).Run(ctx)
	}()

	failed := make(chan error, 1)
	go func() { failed <- httpServer.Serve(listener) }()

	select {
	case err := <-failed:
		stop()
		wg.Wait()
		return fmt.Errorf("http: %w", err)
	case <-ctx.Done():
	}
	// Give requests in flight a moment to finish. WebSocket streams are not
	// waited for: they end with the process.
	shutdown, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	if err := httpServer.Shutdown(shutdown); err != nil {
		httpServer.Close()
	}
	wg.Wait()
	logger.Printf("stopped")
	return nil
}
