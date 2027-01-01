// Package api serves the state of the line over HTTP: REST for the current
// state and the history, WebSocket for a live stream, and the fault that the
// proxy puts on the controller's link. It can also serve the files of the
// dashboard, which uses all of these from a browser.
package api

import (
	"encoding/json"
	"math"
	"net/http"
	"os"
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
	// SetSetpoints writes new setpoints to the plant. nil if the gateway may
	// not change them.
	SetSetpoints func(plant.Setpoints) error
	// SetFoam chooses the foam the plant lays from now on. nil if the gateway
	// may not change it.
	SetFoam func(plant.Foam) error
	// SetPanel tells the saw what to cut: the length of the panels and the
	// cure they need. nil if the gateway may not change it.
	SetPanel func(plant.PanelSpec) error
	// WebDir is the folder of the dashboard's files, served at /. Empty if
	// the gateway serves no page.
	WebDir string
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
	mux.HandleFunc("GET /api/setpoints", s.getSetpoints)
	mux.HandleFunc("PUT /api/setpoints", s.putSetpoints)
	mux.HandleFunc("GET /api/foam", s.getFoam)
	mux.HandleFunc("PUT /api/foam", s.putFoam)
	mux.HandleFunc("GET /api/panel", s.getPanel)
	mux.HandleFunc("PUT /api/panel", s.putPanel)
	if s.WebDir != "" {
		mux.Handle("GET /", s.web())
	}
	return mux
}

// web serves the dashboard: static files that the browser runs. They must
// not be cached without asking, or a rebuilt page keeps showing the old one.
// The policy lets the page load and reach nothing but this gateway.
func (s *Server) web() http.Handler {
	files := http.FileServerFS(os.DirFS(s.WebDir))
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-cache")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("Content-Security-Policy",
			"default-src 'self'; connect-src 'self' ws: wss:; frame-ancestors 'none'")
		files.ServeHTTP(w, r)
	})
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

// history serves GET /api/history?since=SIM_TIME_S&limit=N&every=K: the
// newest N samples after that simulated time, oldest first. With every=K only
// each K-th is kept, counted back from the newest, which is always there: a
// long history for a chart without its full weight.
func (s *Server) history(w http.ResponseWriter, r *http.Request) {
	since := math.Inf(-1)
	limit := defaultHistory
	every := 1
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
	if text := query.Get("every"); text != "" {
		value, err := strconv.Atoi(text)
		if err != nil || value < 1 {
			writeError(w, http.StatusBadRequest, "every must be a positive number")
			return
		}
		every = value
	}
	if every == 1 {
		writeJSON(w, http.StatusOK, s.Store.History(since, limit))
		return
	}
	all := s.Store.History(since, math.MaxInt)
	thinned := make([]plant.Sample, 0, min(limit, len(all)/every+1))
	first := (len(all) - 1) % every // so that the last one kept is the newest
	for i := max(first, 0); i < len(all); i += every {
		thinned = append(thinned, all[i])
	}
	if len(thinned) > limit {
		thinned = thinned[len(thinned)-limit:]
	}
	writeJSON(w, http.StatusOK, thinned)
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

// getSetpoints serves the setpoints the plant holds, as of the last read.
func (s *Server) getSetpoints(w http.ResponseWriter, _ *http.Request) {
	sample, ok := s.Store.Latest()
	if !ok || sample.Setpoints == nil {
		writeError(w, http.StatusNotFound, "no setpoints have been set yet")
		return
	}
	writeJSON(w, http.StatusOK, sample.Setpoints)
}

// putSetpoints serves PUT /api/setpoints with a body like
// {"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60,60]}. All three are
// needed: a recipe is changed as a whole, in one write to the plant.
//
// The answer is what was written. The controller takes it over with its next
// cycle, and GET /api/state shows it once the plant has been read again.
func (s *Server) putSetpoints(w http.ResponseWriter, r *http.Request) {
	if s.SetSetpoints == nil {
		writeError(w, http.StatusNotFound, "this gateway may not change setpoints")
		return
	}
	var body struct {
		LineSpeed *float64   `json:"line_speed_m_s"`
		Oven      *float64   `json:"oven_c"`
		Belt      *[]float64 `json:"belt_c"`
	}
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1024))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&body); err != nil {
		writeError(w, http.StatusBadRequest,
			`body must be JSON like {"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60,60]}`)
		return
	}
	if body.LineSpeed == nil || body.Oven == nil || body.Belt == nil {
		writeError(w, http.StatusBadRequest, "line_speed_m_s, oven_c and belt_c are all needed")
		return
	}
	setpoints := plant.Setpoints{LineSpeed: *body.LineSpeed, Oven: *body.Oven}
	if len(*body.Belt) != len(setpoints.Belt) {
		writeError(w, http.StatusBadRequest, "belt_c needs one temperature per press zone")
		return
	}
	copy(setpoints.Belt[:], *body.Belt)
	if err := setpoints.Validate(); err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if err := s.SetSetpoints(setpoints); err != nil {
		writeError(w, http.StatusBadGateway, "the plant did not take the setpoints: "+err.Error())
		return
	}
	// Answer with what the registers now hold: they have a fixed resolution.
	writeJSON(w, http.StatusOK, plant.SetpointsFromRegisters(setpoints.Registers()))
}

// FoamState is the answer of GET /api/foam.
type FoamState struct {
	Selected  plant.Foam `json:"selected"`   // what was chosen
	Laydown   plant.Foam `json:"laydown"`    // what is being laid
	PressExit plant.Foam `json:"press_exit"` // what the panel leaving the press is made of
}

// getFoam serves the foam on the line, as of the last read.
func (s *Server) getFoam(w http.ResponseWriter, _ *http.Request) {
	sample, ok := s.Store.Latest()
	if !ok {
		writeError(w, http.StatusNotFound, "the plant has not been read yet")
		return
	}
	writeJSON(w, http.StatusOK, FoamState{
		Selected: sample.FoamSelected, Laydown: sample.FoamLaydown, PressExit: sample.FoamPressExit})
}

// putFoam serves PUT /api/foam with a body like {"foam":"pir"}.
//
// The plant lays the new foam from its next step on. The panel already in
// the press keeps the foam it was made with, so "press_exit" follows one
// pass through the press later.
func (s *Server) putFoam(w http.ResponseWriter, r *http.Request) {
	if s.SetFoam == nil {
		writeError(w, http.StatusNotFound, "this gateway may not change the foam")
		return
	}
	var body struct {
		Foam *plant.Foam `json:"foam"`
	}
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1024))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&body); err != nil || body.Foam == nil {
		writeError(w, http.StatusBadRequest, `body must be JSON like {"foam":"pir"}`)
		return
	}
	if _, err := body.Foam.Register(); err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if err := s.SetFoam(*body.Foam); err != nil {
		writeError(w, http.StatusBadGateway, "the plant did not take the foam: "+err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]plant.Foam{"foam": *body.Foam})
}

// getPanel serves what the saw is asked to cut, as of the last read.
func (s *Server) getPanel(w http.ResponseWriter, _ *http.Request) {
	sample, ok := s.Store.Latest()
	if !ok {
		writeError(w, http.StatusNotFound, "the plant has not been read yet")
		return
	}
	writeJSON(w, http.StatusOK, plant.PanelSpec{Length: sample.PanelLength, CureRequired: sample.CureRequired})
}

// putPanel serves PUT /api/panel with a body like
// {"length_m":3.0,"cure_required":0.9}. Both are needed: they go to the
// plant in one write.
//
// The saw cuts the new length from the next panel on: the one it is cutting
// keeps the length it was begun with. The required cure counts from the next
// cut. The answer is what was written.
func (s *Server) putPanel(w http.ResponseWriter, r *http.Request) {
	if s.SetPanel == nil {
		writeError(w, http.StatusNotFound, "this gateway may not change the panel")
		return
	}
	var body struct {
		Length       *float64 `json:"length_m"`
		CureRequired *float64 `json:"cure_required"`
	}
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1024))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&body); err != nil {
		writeError(w, http.StatusBadRequest, `body must be JSON like {"length_m":3.0,"cure_required":0.9}`)
		return
	}
	if body.Length == nil || body.CureRequired == nil {
		writeError(w, http.StatusBadRequest, "length_m and cure_required are both needed")
		return
	}
	spec := plant.PanelSpec{Length: *body.Length, CureRequired: *body.CureRequired}
	if err := spec.Validate(); err != nil {
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if err := s.SetPanel(spec); err != nil {
		writeError(w, http.StatusBadGateway, "the plant did not take the panel: "+err.Error())
		return
	}
	// Answer with what the registers now hold: they have a fixed resolution.
	writeJSON(w, http.StatusOK, plant.PanelSpecFromRegisters(spec.Registers()))
}
