// Package modbus is a Modbus TCP client that reads, and writes only where it
// was told it may.
//
// The gateway watches the plant. It must never command it: a write to the
// command registers would look like a live controller to the plant's
// communication timeout, and a step grant would break a lockstep run. So a
// client from Dial cannot write at all, and one from DialWriter can write to
// one range of registers and nowhere else. The limit sits here, in the one
// place every request passes, not in the care of the callers.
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
	headerSize    = 7
	maxFrameSize  = 260
	maxReadCount  = 125
	maxWriteCount = 123
	unitID        = 1

	readHolding   = 0x03
	readInput     = 0x04
	writeMultiple = 0x10
)

// Client is one connection to a Modbus TCP server. It is not safe for use by
// several goroutines at once.
type Client struct {
	conn        net.Conn
	timeout     time.Duration
	transaction uint16
	buf         [maxFrameSize]byte

	// Holding registers this client may write: [writeFirst, writeFirst+writeCount).
	writeFirst, writeCount uint16
}

// DialWriter connects like Dial, and allows writes to count holding registers
// starting at first.
func DialWriter(addr string, timeout time.Duration, first, count uint16) (*Client, error) {
	c, err := Dial(addr, timeout)
	if err != nil {
		return nil, err
	}
	c.writeFirst, c.writeCount = first, count
	return c, nil
}

// Dial connects to the server at addr. Every later request has to finish
// within timeout. The client can only read.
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

// ErrWriteNotAllowed is returned for a write outside the range the client
// was given. Nothing is sent to the server.
var ErrWriteNotAllowed = errors.New("modbus: this client may not write these registers")

// WriteHolding writes holding registers starting at address, if every one of
// them is in the range this client may write.
func (c *Client) WriteHolding(address uint16, values []uint16) error {
	n := len(values)
	if n < 1 || n > maxWriteCount {
		return fmt.Errorf("modbus: cannot write %d registers in one request", n)
	}
	if address < c.writeFirst || int(address)+n > int(c.writeFirst)+int(c.writeCount) {
		return ErrWriteNotAllowed
	}
	c.transaction++
	body, err := c.exchange(buildWrite(c.buf[:], c.transaction, address, values))
	if err != nil {
		return err
	}
	return checkWrite(body, address, uint16(n))
}

func (c *Client) read(function byte, address, count uint16) ([]uint16, error) {
	if count < 1 || count > maxReadCount {
		return nil, fmt.Errorf("modbus: cannot read %d registers in one request", count)
	}
	c.transaction++
	body, err := c.exchange(buildRead(c.buf[:], c.transaction, function, address, count))
	if err != nil {
		return nil, err
	}
	return parseRead(body, function, count)
}

// exchange sends a request and returns the body of the response, function
// code onwards.
func (c *Client) exchange(request []byte) ([]byte, error) {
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
	return body, nil
}

// buildWrite writes a write request (function 16) into buf and returns the
// frame.
func buildWrite(buf []byte, transaction, address uint16, values []uint16) []byte {
	binary.BigEndian.PutUint16(buf[0:], transaction)
	binary.BigEndian.PutUint16(buf[2:], 0)
	binary.BigEndian.PutUint16(buf[4:], uint16(7+2*len(values)))
	buf[6] = unitID
	buf[7] = writeMultiple
	binary.BigEndian.PutUint16(buf[8:], address)
	binary.BigEndian.PutUint16(buf[10:], uint16(len(values)))
	buf[12] = byte(2 * len(values))
	for i, value := range values {
		binary.BigEndian.PutUint16(buf[13+2*i:], value)
	}
	return buf[:13+2*len(values)]
}

// checkWrite checks a write response, function code onwards.
func checkWrite(body []byte, address, count uint16) error {
	if len(body) < 2 {
		return errors.New("modbus: response too short")
	}
	if body[0] == writeMultiple|0x80 {
		return fmt.Errorf("modbus: write refused with exception %d", body[1])
	}
	if body[0] != writeMultiple || len(body) != 5 ||
		binary.BigEndian.Uint16(body[1:]) != address || binary.BigEndian.Uint16(body[3:]) != count {
		return errors.New("modbus: write response does not match the request")
	}
	return nil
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
