package modbus

import (
	"bytes"
	"net"
	"testing"
	"time"

	"panel-line-sim/gateway/internal/fakeplant"
	"panel-line-sim/gateway/internal/registers"
)

func TestBuildsAReadRequestByteForByte(t *testing.T) {
	var buf [maxFrameSize]byte
	got := buildRead(buf[:], 0x0102, readInput, 0, 27)
	want := []byte{0x01, 0x02, 0x00, 0x00, 0x00, 0x06, 0x01, 0x04, 0x00, 0x00, 0x00, 0x1B}
	if !bytes.Equal(got, want) {
		t.Fatalf("got % X, want % X", got, want)
	}
}

func TestBodySizeComesFromTheHeader(t *testing.T) {
	size, err := bodySize([]byte{0, 7, 0, 0, 0, 5, 1}, 7)
	if err != nil || size != 4 {
		t.Fatalf("got %d, %v", size, err)
	}
	bad := map[string][]byte{
		"another transaction": {0, 8, 0, 0, 0, 5, 1},
		"not modbus":          {0, 7, 0, 1, 0, 5, 1},
		"too short":           {0, 7, 0, 0, 0, 2, 1},
		"too long":            {0, 7, 0, 0, 1, 0, 1},
		"cut off":             {0, 7, 0, 0},
	}
	for name, header := range bad {
		if _, err := bodySize(header, 7); err == nil {
			t.Errorf("%s: accepted", name)
		}
	}
}

func TestParsesAReadResponse(t *testing.T) {
	values, err := parseRead([]byte{0x04, 0x04, 0x12, 0x34, 0x56, 0x78}, readInput, 2)
	if err != nil || values[0] != 0x1234 || values[1] != 0x5678 {
		t.Fatalf("got %v, %v", values, err)
	}
	bad := map[string][]byte{
		"exception":        {0x84, 0x02},
		"another function": {0x03, 0x04, 0, 0, 0, 0},
		"wrong count":      {0x04, 0x02, 0, 0},
		"cut off":          {0x04, 0x04, 0, 0, 0},
		"empty":            {0x04},
	}
	for name, body := range bad {
		if _, err := parseRead(body, readInput, 2); err == nil {
			t.Errorf("%s: accepted", name)
		}
	}
}

func startPlant(t *testing.T) *fakeplant.Plant {
	t.Helper()
	p, err := fakeplant.Start("")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(p.Close)
	return p
}

func TestReadsBothRegisterTablesOverTCP(t *testing.T) {
	p := startPlant(t)
	p.SetInput(registers.InputOvenTemperature, 33315)
	p.SetHolding(registers.HoldingLineSpeed, 100)

	c, err := Dial(p.Addr(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	for i := 0; i < 100; i++ { // many requests on one connection
		input, err := c.ReadInput(0, registers.InputCount)
		if err != nil {
			t.Fatal(err)
		}
		if len(input) != registers.InputCount || input[registers.InputOvenTemperature] != 33315 {
			t.Fatalf("input %v", input)
		}
	}
	holding, err := c.ReadHolding(0, registers.HoldingCount)
	if err != nil || holding[registers.HoldingLineSpeed] != 100 {
		t.Fatalf("holding %v, %v", holding, err)
	}
	// Watching the plant never writes to it.
	if _, writes := p.Requests(); writes != 0 {
		t.Fatalf("%d writes", writes)
	}
}

func TestReportsARefusedRequestAndStaysUsable(t *testing.T) {
	p := startPlant(t)
	c, err := Dial(p.Addr(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	if _, err := c.ReadInput(20, 20); err == nil { // past the end of the map
		t.Fatal("accepted")
	}
	if _, err := c.ReadInput(0, 1); err != nil {
		t.Fatalf("after a refusal: %v", err)
	}
	if _, err := c.ReadInput(0, 0); err == nil {
		t.Fatal("read of nothing accepted")
	}
	if _, err := c.ReadInput(0, 126); err == nil {
		t.Fatal("read past the protocol limit accepted")
	}
}

func TestReportsAPlantThatIsGone(t *testing.T) {
	p := startPlant(t)
	c, err := Dial(p.Addr(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	addr := p.Addr()
	p.Close()
	if _, err := c.ReadInput(0, 1); err == nil {
		t.Fatal("read from a closed plant succeeded")
	}
	if _, err := Dial(addr, 200*time.Millisecond); err == nil {
		t.Fatal("connected to a closed plant")
	}
}

// A plant that takes the request and never answers must not hang the gateway.
func TestGivesUpOnAPlantThatDoesNotAnswer(t *testing.T) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	go func() {
		conn, err := listener.Accept()
		if err == nil {
			defer conn.Close()
			time.Sleep(2 * time.Second)
		}
	}()
	c, err := Dial(listener.Addr().String(), 100*time.Millisecond)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	start := time.Now()
	if _, err := c.ReadInput(0, 1); err == nil {
		t.Fatal("no error")
	}
	if waited := time.Since(start); waited > time.Second {
		t.Fatalf("waited %v", waited)
	}
}
