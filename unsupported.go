//go:build !(((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm))

package qjs

import "sync/atomic"

// There is no image for this platform, so no runtime can be created.

type instance struct {
	runtime *Runtime
	memory  *memory
	control *control
	files   files
	image   *image
}

type control struct {
	args [16]uint64
	text [textSize]byte
}

const textSize, textAddress = 0, 0

type image struct {
	callDirect, freeValue, freeText, getKind, pack, unpack, newString, text imageFunction
}

type imageFunction struct {
	name string
}

type files struct{}

func (files) closeAll() {}

func newInstance(*Runtime) (*instance, error) { return nil, ErrUnsupportedPlatform }

func (*instance) function(name string) imageFunction { return imageFunction{name: name} }

func (*instance) call(*Option, imageFunction, []uint64) (uint64, error) {
	return 0, ErrUnsupportedPlatform
}

func (*instance) close() {}

var templates struct {
	ready atomic.Pointer[template]
	learner
}

type (
	learner  struct{}
	template struct{ state runtimeState }
)

func (learner) learn(*instance, runtimeState) {}

func (*template) copyTo(*instance) {}

type history struct {
	stopped atomic.Bool
}

func (*history) start(*Option) {}

func (*Runtime) addCall(imageFunction, []uint64) {}

// copiedEvaluations is for tests.
var copiedEvaluations atomic.Int64

func (*Runtime) addWord(uint64) {}

func (*Runtime) addData(string) {}

func (*Runtime) addPacked([]byte) {}

func (*Runtime) needsOrder(int) bool { return false }

func (o *EvalOption) evaluateOnce(name string) (uint64, *Value) { return o.evaluateHeld(name) }
