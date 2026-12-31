// Package poller reads the plant on a fixed interval and feeds the store.
package poller

import (
	"context"
	"slices"
	"time"

	"panel-line-sim/gateway/internal/modbus"
	"panel-line-sim/gateway/internal/plant"
	"panel-line-sim/gateway/internal/registers"
	"panel-line-sim/gateway/internal/telemetry"
)

// Poller owns the gateway's connection to the plant.
type Poller struct {
	Addr     string        // host:port of the plant
	Interval time.Duration // between two reads
	Timeout  time.Duration // for connecting and for each request
	Store    *telemetry.Store
	Recorder *telemetry.Recorder // optional
	Logf     func(format string, args ...any)
}

// Run reads the plant until ctx is done. A lost connection is retried on
// every interval: the plant may be restarting.
func (p *Poller) Run(ctx context.Context) {
	var client *modbus.Client
	defer func() {
		if client != nil {
			client.Close()
		}
	}()
	var last []uint16 // the registers of the last recorded sample
	down := ""        // the last error reported, so each is logged once

	ticker := time.NewTicker(p.Interval)
	defer ticker.Stop()
	for {
		raw, err := p.read(&client)
		switch {
		case err != nil:
			if client != nil {
				client.Close()
				client = nil
			}
			if err.Error() != down {
				down = err.Error()
				p.Logf("plant: %v, retrying", err)
			}
			p.Store.SetLink(telemetry.Link{Error: err.Error()})
		default:
			if down != "" || last == nil {
				p.Logf("plant: connected to %s", p.Addr)
				down = ""
			}
			p.Store.SetLink(telemetry.Link{Connected: true})
			// A plant that stands still in lockstep answers the same every
			// time. Only what changed is a new sample.
			if !slices.Equal(raw, last) {
				last = raw
				sample, err := plant.Decode(raw[:registers.InputCount], raw[registers.InputCount:], time.Now())
				if err != nil {
					p.Store.SetLink(telemetry.Link{Error: err.Error()})
					if err.Error() != down {
						down = err.Error()
						p.Logf("%v", err)
					}
					break
				}
				p.Store.Add(sample)
				if p.Recorder != nil {
					if err := p.Recorder.Write(sample); err != nil {
						p.Logf("recording stopped: %v", err)
						p.Recorder = nil
					}
				}
			}
		}
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
	}
}

// read returns the input registers followed by the holding registers.
func (p *Poller) read(client **modbus.Client) ([]uint16, error) {
	if *client == nil {
		c, err := modbus.Dial(p.Addr, p.Timeout)
		if err != nil {
			return nil, err
		}
		*client = c
	}
	input, err := (*client).ReadInput(0, registers.InputCount)
	if err != nil {
		return nil, err
	}
	holding, err := (*client).ReadHolding(0, registers.HoldingCount)
	if err != nil {
		return nil, err
	}
	return append(input, holding...), nil
}
