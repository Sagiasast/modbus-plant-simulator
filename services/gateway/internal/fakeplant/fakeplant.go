// Package fakeplant is a small Modbus TCP server for the tests of the
// gateway: two register tables and the function codes 03, 04, 06 and 16.
// Like the plant it starts with a panel for its saw and refuses one that is
// out of range.
// It is written from the specification and shares no code with the client.
package fakeplant

import (
	"encoding/binary"
	"io"
	"net"
	"sync"

	"panel-line-sim/gateway/internal/registers"
)

// Plant is a running server. Its registers can be changed at any time.
type Plant struct {
	listener net.Listener

	mu       sync.Mutex
	holding  [registers.HoldingCount]uint16
	input    [registers.InputCount]uint16
	requests int
	writes   int
	conns    map[net.Conn]struct{}
	closed   bool
	wg       sync.WaitGroup
}

// Start listens on a free loopback port, or on addr if it is not empty.
func Start(addr string) (*Plant, error) {
	if addr == "" {
		addr = "127.0.0.1:0"
	}
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, err
	}
	p := &Plant{listener: listener, conns: map[net.Conn]struct{}{}}
	p.input[registers.InputMapVersion] = registers.MapVersion
	p.holding[registers.HoldingTimeScale] = 100
	p.holding[registers.HoldingPanelLength] = 300   // 3 m
	p.holding[registers.HoldingCureRequired] = 9000 // 90 %
	p.wg.Add(1)
	go p.accept()
	return p, nil
}

// Addr is the address the plant listens on.
func (p *Plant) Addr() string { return p.listener.Addr().String() }

// Close stops the server and drops every connection.
func (p *Plant) Close() {
	p.listener.Close()
	p.mu.Lock()
	p.closed = true
	for conn := range p.conns {
		conn.Close()
	}
	p.mu.Unlock()
	p.wg.Wait()
}

// SetInput sets one input register.
func (p *Plant) SetInput(address int, value uint16) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.input[address] = value
}

// SetInput32 sets a 32-bit value, high word first.
func (p *Plant) SetInput32(address int, value uint32) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.input[address] = uint16(value >> 16)
	p.input[address+1] = uint16(value)
}

// SetHolding sets one holding register.
func (p *Plant) SetHolding(address int, value uint16) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.holding[address] = value
}

// Holding returns one holding register.
func (p *Plant) Holding(address int) uint16 {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.holding[address]
}

// Requests is the number of requests served so far, Writes the number of
// those that were writes.
func (p *Plant) Requests() (requests, writes int) {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.requests, p.writes
}

func (p *Plant) accept() {
	defer p.wg.Done()
	for {
		conn, err := p.listener.Accept()
		if err != nil {
			return
		}
		p.mu.Lock()
		if p.closed { // accepted while Close was dropping the others
			p.mu.Unlock()
			conn.Close()
			continue
		}
		p.conns[conn] = struct{}{}
		p.wg.Add(1)
		p.mu.Unlock()
		go p.serve(conn)
	}
}

func (p *Plant) serve(conn net.Conn) {
	defer p.wg.Done()
	defer func() {
		conn.Close()
		p.mu.Lock()
		delete(p.conns, conn)
		p.mu.Unlock()
	}()
	var in [260]byte
	for {
		if _, err := io.ReadFull(conn, in[:7]); err != nil {
			return
		}
		length := int(binary.BigEndian.Uint16(in[4:]))
		if length < 2 || length > 254 {
			return
		}
		if _, err := io.ReadFull(conn, in[7:6+length]); err != nil {
			return
		}
		out := p.respond(in[:6+length])
		if _, err := conn.Write(out); err != nil {
			return
		}
	}
}

// valid says whether a holding register may take a value. Only the panel
// has a range here: it is what the gateway writes and the plant may refuse.
func valid(address int, value uint16) bool {
	switch address {
	case registers.HoldingPanelLength:
		return value >= registers.PanelLengthMin && value <= registers.PanelLengthMax
	case registers.HoldingCureRequired:
		return value <= registers.FractionScale
	}
	return true
}

func (p *Plant) respond(request []byte) []byte {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.requests++

	out := append([]byte{}, request[:8]...) // header and function code
	function := request[7]
	refuse := func(code byte) []byte {
		out[7] = function | 0x80
		out = append(out, code)
		binary.BigEndian.PutUint16(out[4:], uint16(len(out)-6))
		return out
	}
	if len(request) < 12 {
		return refuse(3)
	}
	address := int(binary.BigEndian.Uint16(request[8:]))
	count := int(binary.BigEndian.Uint16(request[10:]))

	switch function {
	case 0x03, 0x04:
		table := p.holding[:]
		if function == 0x04 {
			table = p.input[:]
		}
		if count < 1 || address+count > len(table) {
			return refuse(2)
		}
		out = append(out, byte(2*count))
		for _, value := range table[address : address+count] {
			out = binary.BigEndian.AppendUint16(out, value)
		}
	case 0x06:
		if address >= len(p.holding) {
			return refuse(2)
		}
		if !valid(address, uint16(count)) {
			return refuse(3)
		}
		p.holding[address] = uint16(count) // the value sits where the count would
		p.writes++
		out = append(out, request[8:12]...)
	case 0x10:
		if count < 1 || address+count > len(p.holding) || len(request) != 13+2*count {
			return refuse(2)
		}
		for i := 0; i < count; i++ { // all of it or nothing
			if !valid(address+i, binary.BigEndian.Uint16(request[13+2*i:])) {
				return refuse(3)
			}
		}
		for i := 0; i < count; i++ {
			p.holding[address+i] = binary.BigEndian.Uint16(request[13+2*i:])
		}
		p.writes++
		out = append(out, request[8:12]...)
	default:
		return refuse(1)
	}
	binary.BigEndian.PutUint16(out[4:], uint16(len(out)-6))
	return out
}
