package telemetry

import (
	"bytes"
	"strings"
	"testing"
	"time"

	"panel-line-sim/gateway/internal/plant"
)

func at(simTime float64) plant.Sample { return plant.Sample{SimTime: simTime} }

func times(samples []plant.Sample) []float64 {
	out := []float64{}
	for _, s := range samples {
		out = append(out, s.SimTime)
	}
	return out
}

func equal(a, b []float64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func TestAnEmptyStoreHasNothing(t *testing.T) {
	s := NewStore(4)
	if _, ok := s.Latest(); ok {
		t.Fatal("a latest sample out of nowhere")
	}
	if got := s.History(-1, 10); len(got) != 0 {
		t.Fatalf("history %v", got)
	}
	if s.Link().Connected {
		t.Fatal("connected before anything was read")
	}
}

func TestKeepsTheNewestSamplesInOrder(t *testing.T) {
	s := NewStore(4)
	for i := 1; i <= 6; i++ { // two more than fit
		s.Add(at(float64(i)))
	}
	latest, ok := s.Latest()
	if !ok || latest.SimTime != 6 {
		t.Fatalf("latest %v", latest.SimTime)
	}
	if got := times(s.History(-1, 100)); !equal(got, []float64{3, 4, 5, 6}) {
		t.Fatalf("history %v", got)
	}
}

func TestHistoryAfterATimeAndUpToALimit(t *testing.T) {
	s := NewStore(10)
	for i := 1; i <= 8; i++ {
		s.Add(at(float64(i)))
	}
	if got := times(s.History(5, 100)); !equal(got, []float64{6, 7, 8}) {
		t.Fatalf("since 5: %v", got)
	}
	// A limit keeps the newest, still oldest first.
	if got := times(s.History(-1, 3)); !equal(got, []float64{6, 7, 8}) {
		t.Fatalf("limit 3: %v", got)
	}
	if got := times(s.History(8, 100)); len(got) != 0 {
		t.Fatalf("since the newest: %v", got)
	}
}

func TestSubscribersGetEveryNewSample(t *testing.T) {
	s := NewStore(4)
	s.Add(at(1)) // before subscribing: not delivered
	a, b := s.Subscribe(4), s.Subscribe(4)
	s.Add(at(2))
	s.Add(at(3))
	for _, sub := range []*Subscription{a, b} {
		if first, second := <-sub.C, <-sub.C; first.SimTime != 2 || second.SimTime != 3 {
			t.Fatalf("got %v, %v", first.SimTime, second.SimTime)
		}
	}
	a.Unsubscribe()
	a.Unsubscribe() // harmless twice
	if _, open := <-a.C; open {
		t.Fatal("channel still open after Unsubscribe")
	}
	if s.Subscribers() != 1 {
		t.Fatalf("%d subscribers", s.Subscribers())
	}
}

// One client that has stopped reading must not hold up the recording or the
// other clients.
func TestAStuckSubscriberIsDroppedNotWaitedFor(t *testing.T) {
	s := NewStore(4)
	stuck, healthy := s.Subscribe(2), s.Subscribe(100)

	done := make(chan struct{})
	go func() {
		for i := 1; i <= 10; i++ {
			s.Add(at(float64(i)))
		}
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("Add waited for a subscriber")
	}

	received := 0
	for range stuck.C { // what was buffered, then closed
		received++
	}
	if received != 2 {
		t.Fatalf("stuck subscriber got %d samples", received)
	}
	if len(healthy.C) != 10 || s.Subscribers() != 1 {
		t.Fatalf("healthy has %d, %d subscribers", len(healthy.C), s.Subscribers())
	}
	stuck.Unsubscribe() // after being dropped: still harmless
}

func TestRecordsCSVWithOneHeader(t *testing.T) {
	var out bytes.Buffer
	r := NewRecorder(&out)
	sample := plant.Sample{
		WallTime: time.Date(2026, 12, 31, 12, 0, 0, 0, time.UTC),
		SimTime:  5400, StepCount: 54000, Lockstep: true,
		Oven: 60, Belt: [3]float64{55, 60, 60.01}, CureMin: 0.9036, CureCore: 1,
		OvenPower: 16.27, LineSpeed: 0.1, Produced: 540,
		Commands:    plant.Commands{LineSpeed: 0.1, OvenHeater: 0.5422},
		FoamLaydown: plant.FoamPir, FoamPressExit: plant.FoamPur,
		PanelsCut: 178, PanelsRejected: 9, PanelLength: 3,
	}
	if err := r.Write(sample); err != nil {
		t.Fatal(err)
	}
	sample.Setpoints = &plant.Setpoints{LineSpeed: 0.1, Oven: 60, Belt: [3]float64{55, 60, 60}}
	if err := r.Write(sample); err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSuffix(out.String(), "\n"), "\n")
	if len(lines) != 3 || !strings.HasPrefix(lines[0], "wall_time,sim_time_s,") {
		t.Fatalf("lines:\n%s", out.String())
	}
	want := "2026-12-31T12:00:00Z,5400.0,54000,1,0,60.00,55.00,60.00,60.01,0.00,0.00,0.00,0.00,0.00," +
		"0.9036,1.0000,16.27,0.00,0.00,0.00,0.100,540.00,0.100,0.5422,0.0000,0.0000,0.0000"
	// Before anybody set a recipe the setpoint columns are empty.
	if lines[1] != want+",,,,,,pir,pur,178,9,3.00" {
		t.Fatalf("got\n%s\nwant\n%s", lines[1], want+",,,,,,pir,pur,178,9,3.00")
	}
	if lines[2] != want+",0.100,60.00,55.00,60.00,60.00,pir,pur,178,9,3.00" {
		t.Fatalf("got\n%s", lines[2])
	}
	// Every line has as many fields as the header.
	for _, line := range lines[1:] {
		if fields, header := strings.Count(line, ","), strings.Count(lines[0], ","); fields != header {
			t.Fatalf("%d fields under %d headings", fields+1, header+1)
		}
	}
}
