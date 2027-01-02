package qjs

import "encoding/binary"

// memory is the memory of an instance. Addresses are positions in data. The part before
// start can not be used. An empty memory belongs to a closed runtime.
type memory struct {
	data  []byte
	start uint32
	// exposed is true when code outside of this package has got a part of the memory itself.
	exposed bool
}

func (m *memory) Size() uint32 { return uint32(len(m.data)) }

// Read returns the memory itself, not a copy.
func (m *memory) Read(address, size uint32) ([]byte, bool) {
	end := uint64(address) + uint64(size)
	if address < m.start || end > uint64(len(m.data)) {
		return nil, false
	}

	return m.data[address:end:end], true
}

func (m *memory) ReadUint32(address uint32) (uint32, bool) {
	data, ok := m.Read(address, 4)
	if !ok {
		return 0, false
	}

	return binary.LittleEndian.Uint32(data), true
}

func (m *memory) ReadUint64(address uint32) (uint64, bool) {
	data, ok := m.Read(address, 8)
	if !ok {
		return 0, false
	}

	return binary.LittleEndian.Uint64(data), true
}

func (m *memory) WriteUint32(address, value uint32) bool {
	data, ok := m.Read(address, 4)
	if ok {
		binary.LittleEndian.PutUint32(data, value)
	}

	return ok
}

func (m *memory) WriteUint64(address uint32, value uint64) bool {
	data, ok := m.Read(address, 8)
	if ok {
		binary.LittleEndian.PutUint64(data, value)
	}

	return ok
}

// cString returns the text before the first zero.
func cString(data []byte) (string, bool) {
	for i, char := range data {
		if char == 0 {
			return string(data[:i]), true
		}
	}

	return "", false
}

// ReadCString returns the text that starts at the address and ends with a zero.
func (m *memory) ReadCString(address uint32) (string, bool) {
	if address < m.start || uint64(address) >= uint64(len(m.data)) {
		return "", false
	}

	return cString(m.data[address:])
}
