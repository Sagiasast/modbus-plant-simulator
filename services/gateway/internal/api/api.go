// Package api serves the state of the line over HTTP: REST for the current
// state and the history, WebSocket for a live stream, and the fault that the
// proxy puts on the controller's link.
package api

import (
	"encoding/json"
	"math"
	"net/http"
	"strconv"
	"time"

	"panel-line-sim/gateway/internal/plant"
	"panel-line-sim/gateway/internal/proxy"
	"panel-line-sim/gateway/internal/telemetry"
)

const (
	defaultHistory = 1000
	wsBuffer       = 64 // samples a client may fall behind before it is dropped
	wsWriteTimeout = 5 * time.Second
)

// Server holds what the handlers serve.
type Server struct {
	Store *telemetry.Store
	Proxy *proxy.Proxy // nil if the gateway runs without one
}

// State is the answer of GET /api/state.
type State struct {
	Plant  telemetry.Link `json:"plant"`
	Sample *plant.Sample  `json:"sample"` // null until the plant was read once
}

// Handler routes the requests.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /healthz", s.health)
	mux.HandleFunc("GET /api/state", s.state)
	mux.HandleFunc("GET /api/history", s.history)
	mux.HandleFunc("GET /api/ws", s.stream)
	mux.HandleFunc("GET /api/fault", s.getFault)
	mux.HandleFunc("PUT /api/fault", s.putFault)
	return mux
}

func writeJSON(w http.ResponseWriter, status int, value any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(value)
}

func writeError(w http.ResponseWriter, status int, message string) {
	writeJSON(w, status, map[string]string{"error": message})
}

// health says whether the gateway is up. It answers 200 without the plant
// too: the gateway is healthy when it serves, whatever the plant does.
func (s *Server) health(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"status": "ok", "plant": s.Store.Link()})
}

func (s *Server) state(w http.ResponseWriter, _ *http.Request) {
	state := State{Plant: s.Store.Link()}
	if sample, ok := s.Store.Latest(); ok {
		state.Sample = &sample
	}
	writeJSON(w, http.StatusOK, state)
}

// history serves GET /api/history?since=SIM_TIME_S&limit=N: the newest N
// samples after that simulated time, oldest first.
func (s *Server) history(w http.ResponseWriter, r *http.Request) {
	since := math.Inf(-1)
	limit := defaultHistory
	query := r.URL.Query()
	if text := query.Get("since"); text != "" {
		value, err := strconv.ParseFloat(text, 64)
		if err != nil || math.IsNaN(value) {
			writeError(w, http.StatusBadRequest, "since must be a simulated time in seconds")
			return
		}
		since = value
	}
	if text := query.Get("limit"); text != "" {
		value, err := strconv.Atoi(text)
		if err != nil || value < 1 {
			writeError(w, http.StatusBadRequest, "limit must be a positive number")
			return
		}
		limit = value
	}
	writeJSON(w, http.StatusOK, s.Store.History(since, limit))
}

// stream serves GET /api/ws: the latest sample at once, then every new one,
// each as a JSON text frame.
func (s *Server) stream(w http.ResponseWriter, r *http.Request) {
	conn, err := upgrade(w, r)
	if err != nil {
		return
	}
	defer conn.conn.Close()

	// Subscribe before looking at the latest sample, so none is missed.
	sub := s.Store.Subscribe(wsBuffer)
	defer sub.Unsubscribe()

	// The client only sends control frames. Reading them is also how a
	// closed connection is noticed.
	gone := make(chan struct{})
	go func() {
		defer close(gone)
		for {
			opcode, payload, err := conn.read()
			if err != nil {
				return
			}
			switch opcode {
			case opPing:
				conn.write(opPong, payload, wsWriteTimeout)
			case opClose:
				conn.write(opClose, payload, wsWriteTimeout)
				return
			}
		}
	}()

	send := func(sample plant.Sample) bool {
		text, err := json.Marshal(sample)
		return err == nil && conn.write(opText, text, wsWriteTimeout) == nil
	}
	if sample, ok := s.Store.Latest(); ok && !send(sample) {
		return
	}
	for {
		select {
		case <-gone:
			return
		case sample, ok := <-sub.C:
			if !ok { // too slow: the store has dropped this client
				conn.write(opClose, []byte{0x03, 0xF0}, wsWriteTimeout) // 1008, policy
				return
			}
			if !send(sample) {
				return
			}
		}
	}
}

func (s *Server) getFault(w http.ResponseWriter, _ *http.Request) {
	if s.Proxy == nil {
		writeError(w, http.StatusNotFound, "the gateway runs without a proxy")
		return
	}
	writeJSON(w, http.StatusOK, s.Proxy.Status())
}

// putFault serves PUT /api/fault with a body like {"mode":"cut"} or
// {"mode":"delay","delay_ms":500}.
func (s *Server) putFault(w http.ResponseWriter, r *http.Request) {
	if s.Proxy == nil {
		writeError(w, http.StatusNotFound, "the gateway runs without a proxy")
		return
	}
	var fault proxy.Fault
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1024))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&fault); err != nil {
		writeError(w, http.StatusBadRequest, "body must be JSON like {\"mode\":\"cut\"}")
		return
	}
	if err := s.Proxy.SetFault(fault); err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, s.Proxy.Status())
}
