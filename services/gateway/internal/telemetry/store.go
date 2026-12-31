// Package telemetry keeps the recent history of the line and hands new
// samples to whoever is listening.
package telemetry

import (
	"sync"

	"panel-line-sim/gateway/internal/plant"
)

// Link is the state of the gateway's own connection to the plant.
type Link struct {
	Connected bool   `json:"connected"`
	Error     string `json:"error,omitempty"` // why not, in words
}

// Store is a ring of the latest samples. It is safe for use by several
// goroutines.
type Store struct {
	mu          sync.Mutex
	ring        []plant.Sample
	next        int // where the next sample goes
	count       int
	link        Link
	subscribers map[*Subscription]struct{}
}

// Subscription delivers every new sample on C. C is closed when the
// subscriber is too slow, or by Unsubscribe.
type Subscription struct {
	C     chan plant.Sample
	store *Store
}

// NewStore keeps up to capacity samples.
func NewStore(capacity int) *Store {
	if capacity < 1 {
		capacity = 1
	}
	return &Store{ring: make([]plant.Sample, capacity), subscribers: map[*Subscription]struct{}{}}
}

// Add records a sample and passes it on. It never waits for a subscriber: one
// that has stopped reading is dropped, so a stuck client cannot hold up the
// recording or the others.
func (s *Store) Add(sample plant.Sample) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.ring[s.next] = sample
	s.next = (s.next + 1) % len(s.ring)
	if s.count < len(s.ring) {
		s.count++
	}
	for sub := range s.subscribers {
		select {
		case sub.C <- sample:
		default:
			delete(s.subscribers, sub)
			close(sub.C)
		}
	}
}

// SetLink records whether the plant can be reached.
func (s *Store) SetLink(link Link) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.link = link
}

// Link returns whether the plant can be reached.
func (s *Store) Link() Link {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.link
}

// Latest returns the newest sample, if there is one.
func (s *Store) Latest() (plant.Sample, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.count == 0 {
		return plant.Sample{}, false
	}
	return s.ring[(s.next-1+len(s.ring))%len(s.ring)], true
}

// History returns up to limit of the newest samples with a simulated time
// after since, oldest first.
func (s *Store) History(since float64, limit int) []plant.Sample {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]plant.Sample, 0, min(limit, s.count))
	// Walk back from the newest until the limit or the time is reached.
	for i := 1; i <= s.count && len(out) < limit; i++ {
		sample := s.ring[(s.next-i+len(s.ring))%len(s.ring)]
		if sample.SimTime <= since {
			break
		}
		out = append(out, sample)
	}
	for i, j := 0, len(out)-1; i < j; i, j = i+1, j-1 {
		out[i], out[j] = out[j], out[i]
	}
	return out
}

// Subscribe starts delivering new samples. buffer is how many may wait
// before the subscriber counts as stuck.
func (s *Store) Subscribe(buffer int) *Subscription {
	sub := &Subscription{C: make(chan plant.Sample, buffer), store: s}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.subscribers[sub] = struct{}{}
	return sub
}

// Unsubscribe stops the delivery and closes C. It may be called more than once.
func (sub *Subscription) Unsubscribe() {
	sub.store.mu.Lock()
	defer sub.store.mu.Unlock()
	if _, ok := sub.store.subscribers[sub]; ok {
		delete(sub.store.subscribers, sub)
		close(sub.C)
	}
}

// Subscribers is the number of live subscriptions.
func (s *Store) Subscribers() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.subscribers)
}
