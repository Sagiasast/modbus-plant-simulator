package api

import (
	"bufio"
	"crypto/rand"
	"encoding/binary"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"testing"
	"time"

	"panel-line-sim/gateway/internal/fakeplant"
	"panel-line-sim/gateway/internal/plant"
	"panel-line-sim/gateway/internal/proxy"
	"panel-line-sim/gateway/internal/telemetry"
)

func serve(t *testing.T, p *proxy.Proxy) (*httptest.Server, *telemetry.Store) {
	t.Helper()
	store := telemetry.NewStore(100)
	server := httptest.NewServer((&Server{Store: store, Proxy: p}).Handler())
	t.Cleanup(server.Close)
	return server, store
}

func get(t *testing.T, url string, into any) int {
	t.Helper()
	response, err := http.Get(url)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	if into != nil {
		if err := json.NewDecoder(response.Body).Decode(into); err != nil {
			t.Fatalf("%s: %v", url, err)
		}
	}
	return response.StatusCode
}

func put(t *testing.T, url, body string, into any) int {
	t.Helper()
	request, _ := http.NewRequest(http.MethodPut, url, strings.NewReader(body))
	response, err := http.DefaultClient.Do(request)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	if into != nil {
		json.NewDecoder(response.Body).Decode(into)
	}
	return response.StatusCode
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

// ---- REST ---------------------------------------------------------------------

func TestStateBeforeAndAfterTheFirstSample(t *testing.T) {
	server, store := serve(t, nil)

	var state State
	if code := get(t, server.URL+"/api/state", &state); code != 200 {
		t.Fatalf("status %d", code)
	}
	if state.Sample != nil || state.Plant.Connected {
		t.Fatalf("state out of nowhere: %+v", state)
	}

	store.SetLink(telemetry.Link{Connected: true})
	store.Add(plant.Sample{SimTime: 5400, Oven: 60, Belt: [3]float64{55, 60, 60}, CureMin: 0.9036})
	get(t, server.URL+"/api/state", &state)
	if !state.Plant.Connected || state.Sample == nil || state.Sample.CureMin != 0.9036 || state.Sample.Belt[0] != 55 {
		t.Fatalf("state %+v", state.Sample)
	}
}

// The names in the JSON are the interface of the dashboard and the scenarios.
func TestStateUsesTheDocumentedFieldNames(t *testing.T) {
	server, store := serve(t, nil)
	store.Add(plant.Sample{SimTime: 1})
	var raw map[string]map[string]any
	get(t, server.URL+"/api/state", &raw)
	for _, name := range []string{"sim_time_s", "step_count", "lockstep", "comm_timeout", "oven_c", "belt_c",
		"cure_min_press_exit", "oven_power_kw", "press_power_kw", "line_speed_m_s", "produced_m", "commands"} {
		if _, ok := raw["sample"][name]; !ok {
			t.Errorf("no field %q", name)
		}
	}
	if _, ok := raw["plant"]["connected"]; !ok {
		t.Error("no field plant.connected")
	}
}

func TestHistoryWithSinceAndLimit(t *testing.T) {
	server, store := serve(t, nil)
	for i := 1; i <= 8; i++ {
		store.Add(plant.Sample{SimTime: float64(i)})
	}
	var samples []plant.Sample
	get(t, server.URL+"/api/history", &samples)
	if len(samples) != 8 || samples[0].SimTime != 1 || samples[7].SimTime != 8 {
		t.Fatalf("all: %d samples", len(samples))
	}
	get(t, server.URL+"/api/history?since=5&limit=2", &samples)
	if len(samples) != 2 || samples[0].SimTime != 7 || samples[1].SimTime != 8 {
		t.Fatalf("since 5, limit 2: %+v", samples)
	}
	for _, query := range []string{"since=soon", "since=NaN", "limit=0", "limit=many"} {
		if code := get(t, server.URL+"/api/history?"+query, nil); code != 400 {
			t.Errorf("%s: status %d", query, code)
		}
	}
}

func TestAnEmptyHistoryIsAnEmptyList(t *testing.T) {
	server, _ := serve(t, nil)
	response, err := http.Get(server.URL + "/api/history")
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	body, _ := io.ReadAll(response.Body)
	if strings.TrimSpace(string(body)) != "[]" {
		t.Fatalf("body %q", body)
	}
}

func TestHealthAnswersWithoutAPlant(t *testing.T) {
	server, _ := serve(t, nil)
	if code := get(t, server.URL+"/healthz", nil); code != 200 {
		t.Fatalf("status %d", code)
	}
}

func TestOnlyTheDocumentedMethodsAreServed(t *testing.T) {
	server, _ := serve(t, nil)
	response, err := http.Post(server.URL+"/api/state", "application/json", strings.NewReader("{}"))
	if err != nil {
		t.Fatal(err)
	}
	response.Body.Close()
	if response.StatusCode != http.StatusMethodNotAllowed {
		t.Fatalf("POST /api/state: status %d", response.StatusCode)
	}
}

// ---- fault injection ----------------------------------------------------------------

func TestFaultNeedsAProxy(t *testing.T) {
	server, _ := serve(t, nil)
	if code := get(t, server.URL+"/api/fault", nil); code != 404 {
		t.Fatalf("GET: status %d", code)
	}
	if code := put(t, server.URL+"/api/fault", `{"mode":"cut"}`, nil); code != 404 {
		t.Fatalf("PUT: status %d", code)
	}
}

func TestFaultIsSetAndReadBack(t *testing.T) {
	target, err := fakeplant.Start("")
	if err != nil {
		t.Fatal(err)
	}
	defer target.Close()
	p, err := proxy.Listen("127.0.0.1:0", target.Addr(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer p.Close()
	server, _ := serve(t, p)

	var status proxy.Status
	if code := get(t, server.URL+"/api/fault", &status); code != 200 || status.Mode != proxy.ModeNone {
		t.Fatalf("status %d, %+v", code, status)
	}
	if code := put(t, server.URL+"/api/fault", `{"mode":"delay","delay_ms":250}`, &status); code != 200 {
		t.Fatalf("status %d", code)
	}
	if status.Mode != proxy.ModeDelay || status.DelayMs != 250 || p.Status().DelayMs != 250 {
		t.Fatalf("%+v", status)
	}
	for _, body := range []string{`{"mode":"melt"}`, `{"mode":"delay"}`, `not json`, `{"mode":"cut","extra":1}`, ``} {
		if code := put(t, server.URL+"/api/fault", body, nil); code != 400 {
			t.Errorf("%q: status %d", body, code)
		}
	}
	if p.Status().Mode != proxy.ModeDelay {
		t.Fatal("a refused request changed the fault")
	}
}

// ---- setpoints ------------------------------------------------------------------------

func serveWithSetter(t *testing.T, setter func(plant.Setpoints) error) (*httptest.Server, *telemetry.Store) {
	t.Helper()
	store := telemetry.NewStore(100)
	server := httptest.NewServer((&Server{Store: store, SetSetpoints: setter}).Handler())
	t.Cleanup(server.Close)
	return server, store
}

func TestSetpointsAreReadFromTheLatestSample(t *testing.T) {
	server, store := serve(t, nil)
	if code := get(t, server.URL+"/api/setpoints", nil); code != 404 {
		t.Fatalf("before any sample: status %d", code)
	}
	store.Add(plant.Sample{SimTime: 1})
	if code := get(t, server.URL+"/api/setpoints", nil); code != 404 {
		t.Fatalf("before any were set: status %d", code)
	}
	store.Add(plant.Sample{SimTime: 2, Setpoints: &plant.Setpoints{LineSpeed: 0.1, Oven: 60, Belt: [3]float64{55, 60, 60}}})
	var got plant.Setpoints
	if code := get(t, server.URL+"/api/setpoints", &got); code != 200 || got.Oven != 60 || got.Belt[0] != 55 {
		t.Fatalf("status %d, %+v", code, got)
	}
}

func TestSetpointsAreWrittenAsAWhole(t *testing.T) {
	var written []plant.Setpoints
	server, _ := serveWithSetter(t, func(s plant.Setpoints) error {
		written = append(written, s)
		return nil
	})
	var answer plant.Setpoints
	code := put(t, server.URL+"/api/setpoints", `{"line_speed_m_s":0.15,"oven_c":65,"belt_c":[60,65,65.004]}`, &answer)
	want := plant.Setpoints{LineSpeed: 0.15, Oven: 65, Belt: [3]float64{60, 65, 65.004}}
	if code != 200 || len(written) != 1 || written[0] != want {
		t.Fatalf("status %d, written %+v", code, written)
	}
	// The answer is what the registers hold: 0.01 K.
	if answer.Belt[2] != 65 || answer.LineSpeed != 0.15 {
		t.Fatalf("answer %+v", answer)
	}
}

func TestSetpointsThatCannotBeMeantAreRefusedBeforeThePlant(t *testing.T) {
	calls := 0
	server, _ := serveWithSetter(t, func(plant.Setpoints) error { calls++; return nil })
	for _, body := range []string{
		`{"line_speed_m_s":0.1,"oven_c":60}`,                        // belts missing
		`{"oven_c":60,"belt_c":[55,60,60]}`,                         // speed missing
		`{"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60]}`,       // two zones
		`{"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60,60,60]}`, // four zones
		`{"line_speed_m_s":0.1,"oven_c":600,"belt_c":[55,60,60]}`,   // too hot
		`{"line_speed_m_s":-1,"oven_c":60,"belt_c":[55,60,60]}`,     // backwards
		`{"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60,60],"oven_heater":1}`,
		`{"line_speed_m_s":"fast","oven_c":60,"belt_c":[55,60,60]}`,
		`not json`,
		``,
	} {
		if code := put(t, server.URL+"/api/setpoints", body, nil); code != 400 {
			t.Errorf("%q: status %d", body, code)
		}
	}
	if calls != 0 {
		t.Fatalf("%d refused requests reached the plant", calls)
	}
}

func TestSetpointsReportAPlantThatDoesNotTakeThem(t *testing.T) {
	server, _ := serveWithSetter(t, func(plant.Setpoints) error { return io.ErrUnexpectedEOF })
	body := `{"line_speed_m_s":0.1,"oven_c":60,"belt_c":[55,60,60]}`
	if code := put(t, server.URL+"/api/setpoints", body, nil); code != http.StatusBadGateway {
		t.Fatalf("status %d", code)
	}
	// And a gateway that was not given the means says so.
	readOnly, _ := serve(t, nil)
	if code := put(t, readOnly.URL+"/api/setpoints", body, nil); code != 404 {
		t.Fatalf("read-only gateway: status %d", code)
	}
}

// ---- foam -----------------------------------------------------------------------------

func serveWithFoam(t *testing.T, setter func(plant.Foam) error) (*httptest.Server, *telemetry.Store) {
	t.Helper()
	store := telemetry.NewStore(100)
	server := httptest.NewServer((&Server{Store: store, SetFoam: setter}).Handler())
	t.Cleanup(server.Close)
	return server, store
}

func TestFoamIsReadFromTheLatestSample(t *testing.T) {
	server, store := serve(t, nil)
	if code := get(t, server.URL+"/api/foam", nil); code != 404 {
		t.Fatalf("before any sample: status %d", code)
	}
	// A change under way: PIR was chosen and is laid, PUR still comes out.
	store.Add(plant.Sample{SimTime: 1, FoamSelected: plant.FoamPir, FoamLaydown: plant.FoamPir, FoamPressExit: plant.FoamPur})
	var got map[string]string
	if code := get(t, server.URL+"/api/foam", &got); code != 200 {
		t.Fatalf("status %d", code)
	}
	want := map[string]string{"selected": "pir", "laydown": "pir", "press_exit": "pur"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("got %v", got)
	}
}

func TestFoamIsChosenByName(t *testing.T) {
	var chosen []plant.Foam
	server, _ := serveWithFoam(t, func(f plant.Foam) error {
		chosen = append(chosen, f)
		return nil
	})
	var answer map[string]string
	if code := put(t, server.URL+"/api/foam", `{"foam":"pir"}`, &answer); code != 200 || answer["foam"] != "pir" {
		t.Fatalf("status %d, answer %v", code, answer)
	}
	if len(chosen) != 1 || chosen[0] != plant.FoamPir {
		t.Fatalf("chosen %v", chosen)
	}
	for _, body := range []string{
		`{"foam":"none"}`, // not a foam to lay
		`{"foam":"PIR"}`,
		`{"foam":"epoxy"}`,
		`{"foam":2}`,
		`{"foam":"pir","oven_c":60}`,
		`{}`,
		`not json`,
		``,
	} {
		if code := put(t, server.URL+"/api/foam", body, nil); code != 400 {
			t.Errorf("%q: status %d", body, code)
		}
	}
	if len(chosen) != 1 {
		t.Fatalf("%d refused requests reached the plant", len(chosen)-1)
	}
}

func TestFoamReportsAPlantThatDoesNotTakeIt(t *testing.T) {
	// A plant without foam chemistry refuses the write.
	server, _ := serveWithFoam(t, func(plant.Foam) error { return io.ErrUnexpectedEOF })
	if code := put(t, server.URL+"/api/foam", `{"foam":"pur"}`, nil); code != http.StatusBadGateway {
		t.Fatalf("status %d", code)
	}
	readOnly, _ := serve(t, nil)
	if code := put(t, readOnly.URL+"/api/foam", `{"foam":"pur"}`, nil); code != 404 {
		t.Fatalf("read-only gateway: status %d", code)
	}
}

// ---- WebSocket ----------------------------------------------------------------------

// A WebSocket client written for this test from RFC 6455.
type wsClient struct {
	t      *testing.T
	conn   net.Conn
	reader *bufio.Reader
}

func dialWS(t *testing.T, server *httptest.Server) *wsClient {
	t.Helper()
	conn, err := net.Dial("tcp", strings.TrimPrefix(server.URL, "http://"))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { conn.Close() })
	conn.SetDeadline(time.Now().Add(5 * time.Second))
	// The key and the answer to it are the example of RFC 6455, section 1.3.
	io.WriteString(conn, "GET /api/ws HTTP/1.1\r\nHost: gateway\r\nUpgrade: websocket\r\n"+
		"Connection: keep-alive, Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"+
		"Sec-WebSocket-Version: 13\r\n\r\n")
	reader := bufio.NewReader(conn)
	response, err := http.ReadResponse(reader, nil)
	if err != nil {
		t.Fatal(err)
	}
	if response.StatusCode != http.StatusSwitchingProtocols {
		t.Fatalf("handshake: status %d", response.StatusCode)
	}
	if got := response.Header.Get("Sec-WebSocket-Accept"); got != "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=" {
		t.Fatalf("Sec-WebSocket-Accept %q", got)
	}
	return &wsClient{t: t, conn: conn, reader: reader}
}

func (c *wsClient) read() (opcode byte, payload []byte) {
	c.t.Helper()
	var head [2]byte
	if _, err := io.ReadFull(c.reader, head[:]); err != nil {
		c.t.Fatalf("reading a frame: %v", err)
	}
	if head[0]&0x80 == 0 || head[1]&0x80 != 0 {
		c.t.Fatalf("frame is fragmented or masked: % X", head)
	}
	length := uint64(head[1] & 0x7F)
	switch length {
	case 126:
		var ext [2]byte
		io.ReadFull(c.reader, ext[:])
		length = uint64(binary.BigEndian.Uint16(ext[:]))
	case 127:
		var ext [8]byte
		io.ReadFull(c.reader, ext[:])
		length = binary.BigEndian.Uint64(ext[:])
	}
	payload = make([]byte, length)
	if _, err := io.ReadFull(c.reader, payload); err != nil {
		c.t.Fatalf("reading a payload: %v", err)
	}
	return head[0] & 0x0F, payload
}

func (c *wsClient) readSample() plant.Sample {
	c.t.Helper()
	opcode, payload := c.read()
	if opcode != opText {
		c.t.Fatalf("opcode %d, want text", opcode)
	}
	var sample plant.Sample
	if err := json.Unmarshal(payload, &sample); err != nil {
		c.t.Fatalf("%v in %s", err, payload)
	}
	return sample
}

// write sends a masked frame, as a client must.
func (c *wsClient) write(opcode byte, payload []byte) {
	var mask [4]byte
	rand.Read(mask[:])
	frame := []byte{0x80 | opcode, 0x80 | byte(len(payload))}
	frame = append(frame, mask[:]...)
	for i, b := range payload {
		frame = append(frame, b^mask[i%4])
	}
	c.conn.Write(frame)
}

func TestStreamSendsTheLatestSampleThenEveryNewOne(t *testing.T) {
	server, store := serve(t, nil)
	store.Add(plant.Sample{SimTime: 1, Oven: 20})
	c := dialWS(t, server)
	if got := c.readSample(); got.SimTime != 1 || got.Oven != 20 {
		t.Fatalf("first frame %+v", got)
	}
	eventually(t, "the subscription", func() bool { return store.Subscribers() == 1 })
	for i := 2; i <= 20; i++ {
		store.Add(plant.Sample{SimTime: float64(i), Belt: [3]float64{55, 60, 60}})
	}
	for i := 2; i <= 20; i++ {
		if got := c.readSample(); got.SimTime != float64(i) || got.Belt[1] != 60 {
			t.Fatalf("frame %d: %+v", i, got)
		}
	}
}

func TestStreamServesSeveralClients(t *testing.T) {
	server, store := serve(t, nil)
	a, b := dialWS(t, server), dialWS(t, server)
	eventually(t, "both subscriptions", func() bool { return store.Subscribers() == 2 })
	store.Add(plant.Sample{SimTime: 7})
	if a.readSample().SimTime != 7 || b.readSample().SimTime != 7 {
		t.Fatal("a client missed the sample")
	}
}

func TestStreamAnswersPingAndClose(t *testing.T) {
	server, store := serve(t, nil)
	c := dialWS(t, server)
	eventually(t, "the subscription", func() bool { return store.Subscribers() == 1 })

	c.write(opPing, []byte("still there?"))
	if opcode, payload := c.read(); opcode != opPong || string(payload) != "still there?" {
		t.Fatalf("got opcode %d, %q", opcode, payload)
	}
	c.write(opClose, []byte{0x03, 0xE8}) // 1000, normal
	if opcode, _ := c.read(); opcode != opClose {
		t.Fatalf("got opcode %d, want close", opcode)
	}
	eventually(t, "the subscription to end", func() bool { return store.Subscribers() == 0 })
}

func TestStreamNoticesAClientThatDisappears(t *testing.T) {
	server, store := serve(t, nil)
	c := dialWS(t, server)
	eventually(t, "the subscription", func() bool { return store.Subscribers() == 1 })
	c.conn.Close()
	eventually(t, "the subscription to end", func() bool { return store.Subscribers() == 0 })
}

func TestStreamRefusesAPlainRequest(t *testing.T) {
	server, _ := serve(t, nil)
	if code := get(t, server.URL+"/api/ws", nil); code != http.StatusUpgradeRequired {
		t.Fatalf("status %d", code)
	}
}

func TestStreamRefusesAClientThatDoesNotMask(t *testing.T) {
	server, store := serve(t, nil)
	c := dialWS(t, server)
	eventually(t, "the subscription", func() bool { return store.Subscribers() == 1 })
	c.conn.Write([]byte{0x80 | opPing, 0x00}) // no mask bit
	eventually(t, "the connection to be dropped", func() bool { return store.Subscribers() == 0 })
}

func TestHistoryThinnedKeepsTheNewest(t *testing.T) {
	server, store := serve(t, nil)
	for i := 1; i <= 10; i++ {
		store.Add(plant.Sample{SimTime: float64(i)})
	}
	times := func(query string) []float64 {
		var samples []plant.Sample
		if code := get(t, server.URL+"/api/history?"+query, &samples); code != 200 {
			t.Fatalf("%s: status %d", query, code)
		}
		out := []float64{}
		for _, sample := range samples {
			out = append(out, sample.SimTime)
		}
		return out
	}
	for query, want := range map[string][]float64{
		"every=3":               {1, 4, 7, 10},
		"every=4":               {2, 6, 10},
		"every=3&limit=2":       {7, 10},
		"every=3&since=4":       {7, 10},
		"every=100":             {10},
		"every=1&limit=2":       {9, 10},
		"every=2&since=10":      {},
		"every=2&since=8.5":     {10},
		"every=5&limit=1000000": {5, 10},
	} {
		if got := times(query); !slices.Equal(got, want) {
			t.Errorf("%s: got %v, want %v", query, got, want)
		}
	}
	for _, query := range []string{"every=0", "every=-1", "every=often"} {
		if code := get(t, server.URL+"/api/history?"+query, nil); code != 400 {
			t.Errorf("%s: status %d", query, code)
		}
	}
}

// page is a dashboard of one file, served next to the API.
func servePage(t *testing.T) *httptest.Server {
	t.Helper()
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "index.html"), []byte("<!doctype html><title>line</title>"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(filepath.Join(dir, "js"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "js", "main.js"), []byte("export {};"), 0o644); err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer((&Server{Store: telemetry.NewStore(10), WebDir: dir}).Handler())
	t.Cleanup(server.Close)
	return server
}

func fetch(t *testing.T, method, url string) (*http.Response, string) {
	t.Helper()
	request, _ := http.NewRequest(method, url, nil)
	response, err := http.DefaultClient.Do(request)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	body, _ := io.ReadAll(response.Body)
	return response, string(body)
}

func TestTheDashboardIsServedNextToTheAPI(t *testing.T) {
	server := servePage(t)

	response, body := fetch(t, "GET", server.URL+"/")
	if response.StatusCode != 200 || !strings.Contains(body, "<title>line</title>") {
		t.Fatalf("/: status %d, body %q", response.StatusCode, body)
	}
	if got := response.Header.Get("Content-Type"); !strings.HasPrefix(got, "text/html") {
		t.Errorf("/: content type %q", got)
	}
	// A rebuilt page must be seen, and the page may reach only this gateway.
	if response.Header.Get("Cache-Control") != "no-cache" {
		t.Errorf("/: cache control %q", response.Header.Get("Cache-Control"))
	}
	if policy := response.Header.Get("Content-Security-Policy"); !strings.Contains(policy, "default-src 'self'") {
		t.Errorf("/: policy %q", policy)
	}

	response, _ = fetch(t, "GET", server.URL+"/js/main.js")
	if got := response.Header.Get("Content-Type"); response.StatusCode != 200 || !strings.Contains(got, "javascript") {
		t.Errorf("/js/main.js: status %d, content type %q", response.StatusCode, got)
	}

	// The API is still the API, and what does not exist is not the page.
	var state State
	if code := get(t, server.URL+"/api/state", &state); code != 200 {
		t.Errorf("/api/state: status %d", code)
	}
	for _, path := range []string{"/api/nothing", "/nothing.js", "/js/../../etc/passwd"} {
		if response, _ := fetch(t, "GET", server.URL+path); response.StatusCode != 404 {
			t.Errorf("%s: status %d", path, response.StatusCode)
		}
	}
	if response, _ := fetch(t, "PUT", server.URL+"/index.html"); response.StatusCode != 405 {
		t.Errorf("PUT /index.html: status %d", response.StatusCode)
	}
}

func TestWithoutADashboardThereIsNoPage(t *testing.T) {
	server, _ := serve(t, nil)
	if response, _ := fetch(t, "GET", server.URL+"/"); response.StatusCode != 404 {
		t.Errorf("/: status %d", response.StatusCode)
	}
}

// ---- panel ----------------------------------------------------------------------------

func serveWithPanel(t *testing.T, setter func(plant.PanelSpec) error) (*httptest.Server, *telemetry.Store) {
	t.Helper()
	store := telemetry.NewStore(100)
	server := httptest.NewServer((&Server{Store: store, SetPanel: setter}).Handler())
	t.Cleanup(server.Close)
	return server, store
}

func TestPanelIsReadFromTheLatestSample(t *testing.T) {
	server, store := serve(t, nil)
	if code := get(t, server.URL+"/api/panel", nil); code != 404 {
		t.Fatalf("before any sample: status %d", code)
	}
	store.Add(plant.Sample{SimTime: 1, PanelLength: 4.5, CureRequired: 0.85})
	var got map[string]float64
	if code := get(t, server.URL+"/api/panel", &got); code != 200 {
		t.Fatalf("status %d", code)
	}
	want := map[string]float64{"length_m": 4.5, "cure_required": 0.85}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("got %v", got)
	}
}

func TestPanelIsWrittenAsAWhole(t *testing.T) {
	var written []plant.PanelSpec
	server, _ := serveWithPanel(t, func(p plant.PanelSpec) error {
		written = append(written, p)
		return nil
	})
	var answer map[string]float64
	code := put(t, server.URL+"/api/panel", `{"length_m":4.504,"cure_required":0.85}`, &answer)
	if code != 200 || len(written) != 1 || written[0] != (plant.PanelSpec{Length: 4.504, CureRequired: 0.85}) {
		t.Fatalf("status %d, written %+v", code, written)
	}
	// The answer is what the registers hold: centimetres.
	if want := map[string]float64{"length_m": 4.5, "cure_required": 0.85}; !reflect.DeepEqual(answer, want) {
		t.Fatalf("answer %v", answer)
	}
	// The ends of both ranges are in them.
	for _, body := range []string{`{"length_m":2,"cure_required":0}`, `{"length_m":12,"cure_required":1}`} {
		if code := put(t, server.URL+"/api/panel", body, nil); code != 200 {
			t.Errorf("%q: status %d", body, code)
		}
	}
	if len(written) != 3 {
		t.Fatalf("written %+v", written)
	}
}

func TestAPanelThatCannotBeCutIsRefusedBeforeThePlant(t *testing.T) {
	calls := 0
	server, _ := serveWithPanel(t, func(plant.PanelSpec) error { calls++; return nil })
	for _, body := range []string{
		`{"length_m":3}`,                        // cure missing
		`{"cure_required":0.9}`,                 // length missing
		`{"length_m":1.99,"cure_required":0.9}`, // too short
		`{"length_m":12.01,"cure_required":0.9}`,
		`{"length_m":-3,"cure_required":0.9}`,
		`{"length_m":3,"cure_required":1.01}`,
		`{"length_m":3,"cure_required":-0.1}`,
		`{"length_m":3,"cure_required":90}`, // a fraction, not percent
		`{"length_m":"long","cure_required":0.9}`,
		`{"length_m":3,"cure_required":0.9,"foam":"pir"}`,
		`{"length_m":null,"cure_required":0.9}`,
		`{}`,
		`not json`,
		``,
	} {
		if code := put(t, server.URL+"/api/panel", body, nil); code != 400 {
			t.Errorf("%q: status %d", body, code)
		}
	}
	if calls != 0 {
		t.Fatalf("%d refused requests reached the plant", calls)
	}
}

func TestPanelReportsAPlantThatDoesNotTakeIt(t *testing.T) {
	server, _ := serveWithPanel(t, func(plant.PanelSpec) error { return io.ErrUnexpectedEOF })
	body := `{"length_m":3,"cure_required":0.9}`
	if code := put(t, server.URL+"/api/panel", body, nil); code != http.StatusBadGateway {
		t.Fatalf("status %d", code)
	}
	readOnly, _ := serve(t, nil)
	if code := put(t, readOnly.URL+"/api/panel", body, nil); code != 404 {
		t.Fatalf("read-only gateway: status %d", code)
	}
}

// A page goes through the panels of every sample. Before the first cut there
// are none, and that is an empty list, not null.
func TestASampleWithoutPanelsServesAnEmptyList(t *testing.T) {
	server, store := serve(t, nil)
	store.Add(plant.Sample{SimTime: 1})
	response, err := http.Get(server.URL + "/api/state")
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	text, _ := io.ReadAll(response.Body)
	if !strings.Contains(string(text), `"panels":[]`) {
		t.Fatalf("%s", text)
	}
}
