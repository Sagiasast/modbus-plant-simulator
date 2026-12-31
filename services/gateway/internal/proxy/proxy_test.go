package proxy

import (
	"testing"
	"time"

	"panel-line-sim/gateway/internal/fakeplant"
	"panel-line-sim/gateway/internal/modbus"
)

func setup(t *testing.T) (*fakeplant.Plant, *Proxy) {
	t.Helper()
	plant, err := fakeplant.Start("")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(plant.Close)
	p, err := Listen("127.0.0.1:0", plant.Addr(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(p.Close)
	return plant, p
}

func dial(t *testing.T, p *Proxy) *modbus.Client {
	t.Helper()
	c, err := modbus.Dial(p.Addr(), 500*time.Millisecond)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	return c
}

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

func TestPassesRequestsThroughUnchanged(t *testing.T) {
	plant, p := setup(t)
	plant.SetInput(7, 33315)
	c := dial(t, p)
	for i := 0; i < 50; i++ {
		values, err := c.ReadInput(7, 1)
		if err != nil || values[0] != 33315 {
			t.Fatalf("got %v, %v", values, err)
		}
	}
	if status := p.Status(); status.Mode != ModeNone || status.Connections != 1 {
		t.Fatalf("status %+v", status)
	}
}

func TestCutDropsTheLinkAndRefusesANewOne(t *testing.T) {
	_, p := setup(t)
	c := dial(t, p)
	if _, err := c.ReadInput(0, 1); err != nil {
		t.Fatal(err)
	}

	if err := p.SetFault(Fault{Mode: ModeCut}); err != nil {
		t.Fatal(err)
	}
	if _, err := c.ReadInput(0, 1); err == nil {
		t.Fatal("a request got through a cut link")
	}
	eventually(t, "the connection to be gone", func() bool { return p.Status().Connections == 0 })

	// Connecting may still succeed at the TCP level, but nobody answers.
	if again, err := modbus.Dial(p.Addr(), 500*time.Millisecond); err == nil {
		defer again.Close()
		if _, err := again.ReadInput(0, 1); err == nil {
			t.Fatal("a new connection got through a cut link")
		}
	}

	// Healed: a new connection works, as the controller's reconnect would.
	if err := p.SetFault(Fault{Mode: ModeNone}); err != nil {
		t.Fatal(err)
	}
	if _, err := dial(t, p).ReadInput(0, 1); err != nil {
		t.Fatalf("after healing: %v", err)
	}
}

func TestDelayHoldsEveryRequestBack(t *testing.T) {
	_, p := setup(t)
	c := dial(t, p)
	if err := p.SetFault(Fault{Mode: ModeDelay, DelayMs: 80}); err != nil {
		t.Fatal(err)
	}
	start := time.Now()
	if _, err := c.ReadInput(0, 1); err != nil {
		t.Fatal(err)
	}
	if took := time.Since(start); took < 80*time.Millisecond {
		t.Fatalf("answered after %v", took)
	}

	// And back to normal on the same connection.
	if err := p.SetFault(Fault{Mode: ModeNone}); err != nil {
		t.Fatal(err)
	}
	start = time.Now()
	if _, err := c.ReadInput(0, 1); err != nil {
		t.Fatal(err)
	}
	if took := time.Since(start); took > 60*time.Millisecond {
		t.Fatalf("still slow after healing: %v", took)
	}
}

func TestRefusesAFaultItDoesNotKnow(t *testing.T) {
	_, p := setup(t)
	for _, fault := range []Fault{
		{Mode: "melt"},
		{Mode: ""},
		{Mode: ModeDelay},
		{Mode: ModeDelay, DelayMs: -5},
		{Mode: ModeDelay, DelayMs: 100000},
	} {
		if err := p.SetFault(fault); err == nil {
			t.Errorf("%+v accepted", fault)
		}
	}
	if p.Status().Mode != ModeNone {
		t.Fatalf("a refused fault changed the proxy: %+v", p.Status())
	}
}

func TestAPlantThatIsDownClosesTheClient(t *testing.T) {
	plant, p := setup(t)
	plant.Close()
	c, err := modbus.Dial(p.Addr(), 500*time.Millisecond)
	if err != nil {
		return // refused outright is fine too
	}
	defer c.Close()
	if _, err := c.ReadInput(0, 1); err == nil {
		t.Fatal("an answer without a plant")
	}
}
