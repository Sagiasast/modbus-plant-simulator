// Package modbus is a Modbus TCP client that can only read.
//
// The gateway watches the plant. It must never command it: a write from here
// would look like a live controller to the plant's communication timeout, and
// a step grant would break a lockstep run. So this client has no write
// functions at all.
package modbus

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"time"
)

const (
	headerSize   = 7
	maxFrameSize = 260
	maxReadCount = 125
	unitID       = 1

	readHolding = 0x03
	readInput   = 0x04
)

// Client is one connection to a Modbus TCP server. It is not safe for use by
// several goroutines at once.
type Client struct {
	conn        net.Conn
	timeout     time.Duration
	transaction uint16
	buf         [maxFrameSize]byte
}

// Dial connects to the server at addr. Every later request has to finish
// within timeout.
func Dial(addr string, timeout time.Duration) (*Client, error) {
	conn, err := net.DialTimeout("tcp", addr, timeout)
	if err != nil {
		return nil, err
	}
	return &Client{conn: conn, timeout: timeout}, nil
}

// Close closes the connection.
func (c *Client) Close() error { return c.conn.Close() }

// ReadInput reads count input registers starting at address.
func (c *Client) ReadInput(address, count uint16) ([]uint16, error) {
	return c.read(readInput, address, count)
}

// ReadHolding reads count holding registers starting at address.
func (c *Client) ReadHolding(address, count uint16) ([]uint16, error) {
	return c.read(readHolding, address, count)
}

func (c *Client) read(function byte, address, count uint16) ([]uint16, error) {
	if count < 1 || count > maxReadCount {
		return nil, fmt.Errorf("modbus: cannot read %d registers in one request", count)
	}
	c.transaction++
	request := buildRead(c.buf[:], c.transaction, function, address, count)
	if err := c.conn.SetDeadline(time.Now().Add(c.timeout)); err != nil {
		return nil, err
	}
	if _, err := c.conn.Write(request); err != nil {
		return nil, err
	}
	// A TCP stream has no message boundaries: read the header, then the
	// number of bytes it announces.
	if _, err := io.ReadFull(c.conn, c.buf[:headerSize]); err != nil {
		return nil, err
	}
	size, err := bodySize(c.buf[:headerSize], c.transaction)
	if err != nil {
		return nil, err
	}
	body := c.buf[headerSize : headerSize+size]
	if _, err := io.ReadFull(c.conn, body); err != nil {
		return nil, err
	}
	return parseRead(body, function, count)
}

// buildRead writes a read request into buf and returns the frame.
func buildRead(buf []byte, transaction uint16, function byte, address, count uint16) []byte {
	binary.BigEndian.PutUint16(buf[0:], transaction)
	binary.BigEndian.PutUint16(buf[2:], 0) // protocol id: Modbus
	binary.BigEndian.PutUint16(buf[4:], 6) // bytes that follow
	buf[6] = unitID
	buf[7] = function
	binary.BigEndian.PutUint16(buf[8:], address)
	binary.BigEndian.PutUint16(buf[10:], count)
	return buf[:12]
}

// bodySize returns the number of bytes that follow a response header.
func bodySize(header []byte, transaction uint16) (int, error) {
	if len(header) < headerSize {
		return 0, errors.New("modbus: header too short")
	}
	if binary.BigEndian.Uint16(header[2:]) != 0 {
		return 0, errors.New("modbus: not a Modbus TCP response")
	}
	if binary.BigEndian.Uint16(header[0:]) != transaction {
		return 0, errors.New("modbus: response to a different request")
	}
	length := int(binary.BigEndian.Uint16(header[4:]))
	// The length counts the unit id, then at least a function code and a byte.
	if length < 3 || length > maxFrameSize-6 {
		return 0, errors.New("modbus: impossible length")
	}
	return length - 1, nil
}

// parseRead takes the registers out of a read response, function code onwards.
func parseRead(body []byte, function byte, count uint16) ([]uint16, error) {
	if len(body) < 2 {
		return nil, errors.New("modbus: response too short")
	}
	if body[0] == function|0x80 {
		return nil, fmt.Errorf("modbus: function %d refused with exception %d", function, body[1])
	}
	if body[0] != function {
		return nil, errors.New("modbus: response to a different function")
	}
	if int(body[1]) != 2*int(count) || len(body) != 2+2*int(count) {
		return nil, errors.New("modbus: read response of the wrong size")
	}
	values := make([]uint16, count)
	for i := range values {
		values[i] = binary.BigEndian.Uint16(body[2+2*i:])
	}
	return values, nil
}
