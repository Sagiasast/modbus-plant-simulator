package poller

import (
	"context"
	"sync"
	"testing"
	"time"

	"panel-line-sim/gateway/internal/fakeplant"
	"panel-line-sim/gateway/internal/registers"
	"panel-line-sim/gateway/internal/telemetry"
)

// eventually waits for a condition that another goroutine brings about.
func eventually(t *testing.T, what string, condition func() bool) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for !condition() {
		if time.Now().After(deadline) {
			t.Fatalf("timed out waiting for %s", what)
		}
		time.Sleep(2 * time.Millisecond)
	}
}

func start(t *testing.T, addr string) *telemetry.Store {
	t.Helper()
	store := telemetry.NewStore(100)
	ctx, cancel := context.WithCancel(context.Background())
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		(&Poller{
			Addr: addr, Interval: 5 * time.Millisecond, Timeout: 200 * time.Millisecond,
			Store: store, Logf: func(string, ...any) {},
		}).Run(ctx)
	}()
	t.Cleanup(func() {
		cancel()
		wg.Wait()
	})
	return store
}

func TestRecordsASampleWhenThePlantChanges(t *testing.T) {
	p, err := fakeplant.Start("")
	if err != nil {
		t.Fatal(err)
	}
	defer p.Close()
	p.SetInput(registers.InputOvenTemperature, 29315)
	store := start(t, p.Addr())

	eventually(t, "the first sample", func() bool { _, ok := store.Latest(); return ok })
	if !store.Link().Connected {
		t.Fatal("link not reported as connected")
	}

	// A plant that stands still gives one sample, however often it is read.
	before, _ := p.Requests()
	eventually(t, "more reads", func() bool { n, _ := p.Requests(); return n > before+10 })
	if got := len(store.History(-1, 100)); got != 1 {
		t.Fatalf("%d samples from an unchanged plant", got)
	}

	p.SetInput32(registers.InputSimTime, 1000)
	p.SetInput(registers.InputOvenTemperature, 30315)
	eventually(t, "the second sample", func() bool {
		s, _ := store.Latest()
		return s.SimTime == 1 && s.Oven == 30
	})

	// A change of the commands is a new sample too.
	p.SetHolding(registers.HoldingOvenHeater, 5000)
	eventually(t, "the command to show", func() bool { s, _ := store.Latest(); return s.Commands.OvenHeater == 0.5 })

	// Whatever it reads, the gateway never writes to the plant.
	if _, writes := p.Requests(); writes != 0 {
		t.Fatalf("%d writes to the plant", writes)
	}
}

func TestReportsALostPlantAndFindsItAgain(t *testing.T) {
	p, err := fakeplant.Start("")
	if err != nil {
		t.Fatal(err)
	}
	addr := p.Addr()
	store := start(t, addr)
	eventually(t, "the first sample", func() bool { _, ok := store.Latest(); return ok })

	p.Close()
	eventually(t, "the link to go down", func() bool { l := store.Link(); return !l.Connected && l.Error != "" })
	// The last sample is still served: it is the last thing known.
	if _, ok := store.Latest(); !ok {
		t.Fatal("history lost with the link")
	}

	p, err = fakeplant.Start(addr)
	if err != nil {
		t.Skipf("the port was taken in the meantime: %v", err)
	}
	defer p.Close()
	p.SetInput32(registers.InputSimTime, 5000)
	eventually(t, "the link to come back", func() bool { return store.Link().Connected })
	eventually(t, "a sample of the new plant", func() bool { s, _ := store.Latest(); return s.SimTime == 5 })
}

func TestReportsAPlantWithAnotherRegisterMap(t *testing.T) {
	p, err := fakeplant.Start("")
	if err != nil {
		t.Fatal(err)
	}
	defer p.Close()
	p.SetInput(registers.InputMapVersion, registers.MapVersion+1)
	store := start(t, p.Addr())

	eventually(t, "the mismatch to be reported", func() bool { return store.Link().Error != "" })
	if _, ok := store.Latest(); ok {
		t.Fatal("a sample was decoded from an unknown map")
	}
}
