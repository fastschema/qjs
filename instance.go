//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

import (
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"sync"
	"unsafe"
)

// QuickJS is compiled to a file with machine code, the image, for each architecture. See
// csrc for its sources. The image has no variables, so all instances use the same copy. The
// memory of an instance is a region, which csrc/state.h describes.

const (
	// stateOffset and the numbers of the exits must match csrc/state.h.
	stateOffset = stackEnd + 4096

	exitDone      = 0
	exitAbort     = 1
	exitGrow      = 2
	exitYield     = 3
	exitClock     = 4
	exitRandom    = 5
	exitSleep     = 6
	exitCallGo    = 7
	exitWait      = 8
	exitReleaseGo = 9
	exitFile      = 10
	exitCode      = 11
	// exitCodeFunction and exitFlushCode are only used on arm64.
	exitCodeFunction = 12
	exitFlushCode    = 13

	codeProtect = 0
	codeFlush   = 1
	flushInGo   = 1

	// JavaScript can use stackFactor times MaxStackSize, see csrc/qjs.h. The reserve is for C
	// functions that do not check the stack.
	maxJSStack   = 1 << 20
	stackReserve = 1 << 20

	// startSize is the size of the memory of a new instance, with the stack.
	startSize = stackEnd + 1<<20
	// usedSize is the size of the memory after the stack that every instance uses at once.
	usedSize = 320 << 10
	// The heap of an instance gets huge pages from here on, and its machine code after the first hugePage
	// bytes. So an instance that needs little memory does not take more.
	hugeHeap = stackEnd + 16<<20
)

// control is the memory that Go shares with the image. It must match csrc/state.h.
type control struct {
	goSP   uint64
	cSP    uint64
	reason uint64
	args   [16]uint64
	// text holds short strings and packed values. Each call can change it.
	text [textSize]byte
}

const (
	textSize    = 4096 - 19*wordSize
	textAddress = stackEnd + 19*wordSize
)

type imageFunction struct {
	name    string
	address uintptr
	params  int
}

// image is the machine code. All instances use the same one.
type image struct {
	enter, resume uintptr
	exports       map[string]imageFunction

	// The functions that are called most often.
	callDirect, freeValue, freeText, getKind, pack, unpack, newString, text imageFunction
}

// callImage calls enter or resume of the image. Function is only used by enter.
//
//go:noescape
func callImage(address uintptr, control *control, function uintptr)

var loadImage = sync.OnceValues(func() (*image, error) {
	if !supportsImage() {
		return nil, fmt.Errorf("%w: the processor is too old", ErrUnsupportedPlatform)
	}

	code, err := mapCode(imageBytes, relocateImage)
	if err != nil {
		return nil, fmt.Errorf("failed to load QuickJS: %w", err)
	}

	return parseImage(code), nil
})

const wordSize = 8

// readPointer reads a pointer of C code.
func readPointer(data []byte) uint64 {
	if pointerSize == 4 {
		return uint64(binary.LittleEndian.Uint32(data))
	}

	return binary.LittleEndian.Uint64(data)
}

func putPointer(data []byte, value uint64) {
	if pointerSize == 4 {
		binary.LittleEndian.PutUint32(data, uint32(value))

		return
	}

	binary.LittleEndian.PutUint64(data, value)
}

// relocateImage adds the address of the image to all pointers in it. The list of them has the
// format RELR: an address, and then bitmaps for the words that follow. The header has the
// position of the list, see csrc/image/header.c.
func relocateImage(code []byte) {
	const listStart, listEnd = wordSize + 4*pointerSize, wordSize + 5*pointerSize

	base := uint64(uintptr(unsafe.Pointer(&code[0])))
	relocate := func(position uint64) { putPointer(code[position:], readPointer(code[position:])+base) }
	list := code[readPointer(code[listStart:]):readPointer(code[listEnd:])]

	var position uint64

	for ; len(list) > 0; list = list[pointerSize:] {
		entry := readPointer(list)
		if entry&1 == 0 {
			relocate(entry)

			position = entry + pointerSize

			continue
		}

		const bits = 8*pointerSize - 1

		for i := range uint64(bits) {
			if entry>>(i+1)&1 != 0 {
				relocate(position + i*pointerSize)
			}
		}

		position += bits * pointerSize
	}
}

// parseImage reads the header and the table of functions.
func parseImage(code []byte) *image {
	base := uint64(uintptr(unsafe.Pointer(&code[0])))
	// The header starts with a text of wordSize bytes.
	header := func(i uint64) uint64 { return readPointer(code[wordSize+i*pointerSize:]) }
	text := func(position uint64) string {
		value, _ := cString(code[position:])

		return value
	}

	parsed := &image{
		enter:   uintptr(header(0)),
		resume:  uintptr(header(1)),
		exports: map[string]imageFunction{},
	}

	// Each entry has the name, the address and the number of parameters, which has wordSize bytes.
	for entry := header(2) - base; entry < header(3)-base; entry += 2*pointerSize + wordSize {
		name := text(readPointer(code[entry:]) - base)
		parsed.exports[name] = imageFunction{
			name:    name,
			address: uintptr(readPointer(code[entry+pointerSize:])),
			params:  int(binary.LittleEndian.Uint64(code[entry+2*pointerSize:])),
		}
	}

	parsed.callDirect = parsed.exports["QJS_CallDirect"]
	parsed.freeValue = parsed.exports["QJS_FreeValue"]
	parsed.freeText = parsed.exports["QJS_FreeText"]
	parsed.getKind = parsed.exports["QJS_GetKind"]
	parsed.pack = parsed.exports["QJS_Pack"]
	parsed.unpack = parsed.exports["QJS_Unpack"]
	parsed.newString = parsed.exports["QJS_NewStringLen"]
	parsed.text = parsed.exports["QJS_Text"]

	return parsed
}

// instance runs the image with its own memory. It is only used while the gate of the runtime
// is held.
type instance struct {
	image   *image
	runtime *Runtime
	region  region
	memory  *memory
	control *control
	files   files
	// codeSize is the size of the memory for machine code that the instance has.
	codeSize uint64

	// dropRegion is true if the next runtime must not get the same region.
	dropRegion bool
	// active is the number of calls that have started and not ended.
	active int
	closed bool
}

func newInstance(r *Runtime) (*instance, error) {
	stack := r.option.MaxStackSize
	if stack <= 0 || stack > maxJSStack {
		stack = maxJSStack
	}

	// The memory can only be made usable in pages.
	start := (stackEnd - stackFactor*stack - stackReserve) &^ (64<<10 - 1)

	size := regionSizeFor(r.option.MemoryLimit)

	reserved, ok := takeRegion(start, size)
	if !ok {
		var err error
		if reserved, err = newRegion(start, size); err != nil {
			return nil, err
		}
	}

	return newInstanceIn(r, reserved, start)
}

// newInstanceIn creates an instance with memory that can be used from start to startSize.
func newInstanceIn(r *Runtime, reserved region, start int) (*instance, error) {
	loaded, err := loadImage()
	if err != nil {
		return nil, err
	}

	inst := &instance{
		image:   loaded,
		runtime: r,
		region:  reserved,
		memory:  &memory{data: reserved.data[:startSize], start: uint32(start)},
		control: (*control)(unsafe.Pointer(&reserved.data[stackEnd])),
		files:   newFiles(r.option),
	}
	inst.control.cSP = uint64(uintptr(unsafe.Pointer(inst.control)))
	inst.setHeapEnd()

	return inst, nil
}

// newRegion gets memory from the system. It can be used from start to startSize.
func newRegion(start, size int) (region, error) {
	reserved, err := reserveRegion(size)
	if err != nil {
		return region{}, fmt.Errorf("failed to reserve memory: %w", err)
	}

	if err = reserved.commit(start, startSize); err != nil {
		reserved.release()

		return region{}, fmt.Errorf("failed to allocate memory: %w", err)
	}

	reserved.populate(stackEnd, stackEnd+usedSize)

	return reserved, nil
}

func (inst *instance) function(name string) imageFunction {
	// These are called so often that the map would be seen.
	switch name {
	case "QJS_NewStringLen":
		return inst.image.newString
	case "QJS_Text":
		return inst.image.text
	}

	function, ok := inst.image.exports[name]
	if !ok {
		panic(fmt.Errorf("function %s not found", name))
	}

	return function
}

// call calls an exported function.
func (inst *instance) call(option *Option, function imageFunction, args []uint64) (result uint64, err error) {
	if len(args) != function.params {
		return 0, fmt.Errorf("expected %d params, but passed %d", function.params, len(args))
	}

	if inst.closed {
		return 0, errInstanceClosed
	}

	if option.CloseOnContextDone && option.Context.Err() != nil {
		return 0, errContextDone
	}

	control := inst.control
	// Calls that wait for this one have used the stack up to here.
	stack := control.cSP
	inst.active++

	returned := false

	defer func() {
		// Go functions panic to stop the script. The part of the stack that it has used is just
		// used again.
		if !returned {
			if failure := AnyToError(recover()); failure != nil {
				err = failure
			}
		}

		inst.active--

		if !inst.closed {
			control.cSP = stack
		} else if inst.active == 0 {
			inst.releaseRegion()
		}
	}()

	copy(control.args[:], args)
	callImage(inst.image.enter, control, function.address)

	for control.reason != exitDone {
		// The memory of control is used again by nested calls.
		reason, args := control.reason, [4]uint64(control.args[:4])
		value := inst.handleExit(option, reason, args)

		if inst.closed {
			panic(errInstanceClosed)
		}

		control.args[0] = value
		callImage(inst.image.resume, control, 0)
	}

	returned = true

	return control.args[0], nil
}

// handleExit does what the image needs from Go. It panics if the script must not go on.
func (inst *instance) handleExit(option *Option, reason uint64, args [4]uint64) uint64 {
	r := inst.runtime

	if !r.history.stopped.Load() && isOutside(reason, args) {
		r.stopHistory()
	}

	switch reason {
	case exitAbort:
		if args[0] == 0 {
			panic(errAborted)
		}

		panic(&ExitError{Code: int(int32(args[1]))})
	case exitGrow:
		return inst.grow(args[0], args[1])
	case exitYield:
		// The machine code is left regularly, because Go can not stop it. The garbage collector
		// must stop all goroutines, and can do it here.
		checkContext(option)
	case exitClock:
		if args[0] == 0 {
			return uint64(wallTime())
		}

		return uint64(preciseTime()) + 1
	case exitRandom:
		data, ok := inst.memory.Read(uint32(args[0]), uint32(args[1]))
		if !ok {
			panic(ErrIndexOutOfRange)
		}

		if _, err := rand.Read(data); err != nil {
			panic(fmt.Errorf("failed to read random numbers: %w", err))
		}
	case exitSleep:
		r.gate.sleep(int64(args[0]))
		checkContext(option)
	case exitCallGo:
		return r.callGoFunction(args[0], uint32(args[1]), uint32(args[2]))
	case exitWait:
		r.hostWait(uint32(args[0]))
		checkContext(option)
	case exitReleaseGo:
		r.registry.Unregister(args[0])
	case exitFile:
		return uint64(inst.files.do(inst.memory, args))
	case exitCode:
		return inst.growCode(args[0])
	case exitCodeFunction:
		return codeFunction(args[0])
	case exitFlushCode:
		flushCode(uintptr(args[0]), uintptr(args[1]))
	default:
		panic(errAborted)
	}

	return 0
}

// isOutside returns true if what QuickJS does next can depend on more than the calls that it has got.
func isOutside(reason uint64, args [4]uint64) bool {
	switch reason {
	case exitGrow, exitYield, exitReleaseGo, exitCode, exitCodeFunction, exitFlushCode:
		return false
	case exitClock:
		// See monotonic_ms in csrc/helpers.c.
		return args[1] == 0
	default:
		return true
	}
}

func checkContext(option *Option) {
	if option.CloseOnContextDone && option.Context.Err() != nil {
		panic(errContextDone)
	}
}

// grow makes more memory after end usable. It returns 0 if there is no more.
func (inst *instance) grow(end, more uint64) uint64 {
	// Nothing uses the memory between the heap and the code.
	limit := len(inst.region.data) - codeSpace - 64<<10
	if end != uint64(len(inst.memory.data)) || more > uint64(limit)-end {
		return 0
	}

	err := inst.region.commitHuge(int(end), int(end+more), hugeHeap, limit, inst.region.commit)
	if err != nil {
		inst.runtime.stopHistory()

		return 0
	}

	inst.memory.data = inst.region.data[:end+more]

	return 1
}

// growCode returns the address of more memory for machine code, which can be written and executed.
// It returns 0 if the system does not allow it or if there is no more. QuickJS works without it.
// Only the memory that QuickJS has asked for counts as memory of the process.
func (inst *instance) growCode(size uint64) uint64 {
	const granularity = 64 << 10

	if !supportsJIT || inst.runtime.option.DisableJIT || size == 0 || size > codeSpace {
		return 0
	}

	size = (size + granularity - 1) &^ (granularity - 1)
	if size > codeSpace-inst.codeSize {
		return 0
	}

	address, err := inst.region.makeCode(int(inst.codeSize), int(inst.codeSize+size))
	if err != nil {
		inst.runtime.stopHistory()

		return 0
	}

	inst.codeSize += size

	return uint64(address)
}

// close releases the memory, or lets the calls that still wait for Go functions do it.
func (inst *instance) close() {
	if inst.closed {
		return
	}

	inst.closed = true
	inst.files.closeAll()

	if inst.active == 0 {
		inst.releaseRegion()
	}
}

var (
	errInstanceClosed = errors.New("the instance is closed")
	errContextDone    = errors.New("the context is done")
	errAborted        = errors.New("QuickJS has aborted")
)

// setHeapEnd tells malloc where the memory ends, see malloc_state in csrc/state.h.
func (inst *instance) setHeapEnd() {
	end := uint64(uintptr(unsafe.Pointer(inst.control))) - stackEnd + uint64(len(inst.memory.data))
	putPointer(inst.memory.data[stateOffset+pointerSize:], end)
}
