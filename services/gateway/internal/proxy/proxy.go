// Package proxy sits between the controller and the plant, so that the link
// between them can be broken on purpose.
//
// The gateway never writes to the plant itself. To test what happens when the
// controller is cut off, it makes the real failure happen on the real path:
// the controller's own connection goes through this proxy, which can drop it
// or slow it down. The plant's communication timeout and the controller's
// reconnect are then tested as they would work on a real line.
package proxy

import (
	"errors"
	"fmt"
	"net"
	"sync"
	"time"
)

// Fault modes.
const (
	ModeNone  = "none"  // pass everything through
	ModeCut   = "cut"   // drop every connection and refuse new ones
	ModeDelay = "delay" // hold every request back by DelayMs
)

// Fault is what the proxy does to the link.
type Fault struct {
	Mode    string `json:"mode"`
	DelayMs int    `json:"delay_ms"`
}

// Status is the fault and what goes through the proxy right now.
type Status struct {
	Fault
	Connections int `json:"connections"`
}

// Proxy forwards TCP connections to the plant.
type Proxy struct {
	target   string
	timeout  time.Duration
	listener net.Listener

	mu    sync.Mutex
	fault Fault
	conns map[net.Conn]struct{} // both ends of every forwarded connection
	pairs int
	wg    sync.WaitGroup
}

// Listen starts a proxy on addr that forwards to target.
func Listen(addr, target string, timeout time.Duration) (*Proxy, error) {
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, err
	}
	p := &Proxy{
		target:   target,
		timeout:  timeout,
		listener: listener,
		fault:    Fault{Mode: ModeNone},
		conns:    map[net.Conn]struct{}{},
	}
	p.wg.Add(1)
	go p.accept()
	return p, nil
}

// Addr is the address the proxy listens on.
func (p *Proxy) Addr() string { return p.listener.Addr().String() }

// Close stops the proxy and drops every connection.
func (p *Proxy) Close() {
	p.listener.Close()
	p.mu.Lock()
	p.dropAll()
	p.mu.Unlock()
	p.wg.Wait()
}

// Status returns the current fault and the number of forwarded connections.
func (p *Proxy) Status() Status {
	p.mu.Lock()
	defer p.mu.Unlock()
	return Status{Fault: p.fault, Connections: p.pairs}
}

// SetFault changes what the proxy does to the link, from now on.
func (p *Proxy) SetFault(f Fault) error {
	switch f.Mode {
	case ModeNone, ModeCut:
		f.DelayMs = 0
	case ModeDelay:
		if f.DelayMs < 1 || f.DelayMs > 60000 {
			return errors.New("delay_ms must be 1 to 60000")
		}
	default:
		return fmt.Errorf("mode must be %q, %q or %q", ModeNone, ModeCut, ModeDelay)
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	p.fault = f
	if f.Mode == ModeCut {
		p.dropAll()
	}
	return nil
}

// dropAll closes every forwarded connection. The caller holds the lock.
func (p *Proxy) dropAll() {
	for conn := range p.conns {
		conn.Close()
	}
}

func (p *Proxy) accept() {
	defer p.wg.Done()
	for {
		client, err := p.listener.Accept()
		if err != nil {
			return
		}
		p.wg.Add(1)
		go p.forward(client)
	}
}

func (p *Proxy) forward(client net.Conn) {
	defer p.wg.Done()
	defer client.Close()

	if p.Status().Mode == ModeCut {
		return // the link is down: nobody is there
	}
	plant, err := net.DialTimeout("tcp", p.target, p.timeout)
	if err != nil {
		return
	}
	defer plant.Close()

	p.mu.Lock()
	if p.fault.Mode == ModeCut { // cut while connecting
		p.mu.Unlock()
		return
	}
	p.conns[client] = struct{}{}
	p.conns[plant] = struct{}{}
	p.pairs++
	p.mu.Unlock()
	defer func() {
		p.mu.Lock()
		delete(p.conns, client)
		delete(p.conns, plant)
		p.pairs--
		p.mu.Unlock()
	}()

	// When either direction ends, close both ends so the other one ends too.
	done := make(chan struct{}, 2)
	go func() { p.pipe(plant, client, true); done <- struct{}{} }()
	go func() { p.pipe(client, plant, false); done <- struct{}{} }()
	<-done
	client.Close()
	plant.Close()
	<-done
}

// pipe copies from src to dst. Requests, on their way to the plant, are held
// back while a delay is set.
func (p *Proxy) pipe(dst, src net.Conn, request bool) {
	buf := make([]byte, 1024)
	for {
		n, err := src.Read(buf)
		if n > 0 {
			if request {
				p.mu.Lock()
				delay := time.Duration(p.fault.DelayMs) * time.Millisecond
				p.mu.Unlock()
				if delay > 0 {
					time.Sleep(delay)
				}
			}
			if _, werr := dst.Write(buf[:n]); werr != nil {
				return
			}
		}
		if err != nil {
			return
		}
	}
}
