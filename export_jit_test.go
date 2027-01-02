//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

// CodeSize returns the size of the memory for machine code that the just-in-time compiler has. It is 0
// after Close.
func (r *Runtime) CodeSize() int {
	if r.instance == nil {
		return 0
	}

	return int(r.instance.codeSize)
}

// LimitCode lets the just-in-time compiler have only this much more memory for machine code.
func (r *Runtime) LimitCode(size int) { r.instance.codeSize = codeSpace - uint64(size) }

// GrowCode asks for memory as the just-in-time compiler does. It returns the address or 0.
func (r *Runtime) GrowCode(size uint64) uint64 { return r.instance.growCode(size) }
