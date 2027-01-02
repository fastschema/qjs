package qjs

import (
	"math"
	"runtime"
	"time"
)

// QuickJS stores values as 64-bit numbers for Go. The high 32 bits are the type,
// unless the value is a float.
const (
	tagFirst         = -9
	tagBigInt        = -9
	tagSymbol        = -8
	tagString        = -7
	tagStringRope    = -6
	tagObject        = -1
	tagInt           = 0
	tagBool          = 1
	tagNull          = 2
	tagUndefined     = 3
	tagUninitialized = 4
	tagException     = 6
	tagShortBigInt   = 7
	tagFloat64       = 8

	tagShift = 32

	rawNull      = uint64(tagNull) << tagShift
	rawUndefined = uint64(tagUndefined) << tagShift
	rawException = uint64(tagException) << tagShift
)

// valueKind is the type of a JavaScript value. Keep it in sync with QJS_GetKind.
type valueKind int

const (
	kindOther valueKind = iota
	kindUndefined
	kindNull
	kindBool
	kindNumber
	kindBigInt
	kindString
	kindSymbol
	kindObject
	kindError
	kindFunction
	kindArray
	kindDate
	kindRegExp
	kindMap
	kindSet
	kindArrayBuffer
	kindTypedArray
	kindDataView
	kindPromise
	kindProxyValue
)

// kindNames holds the results of Value.Type.
var kindNames = map[valueKind]string{
	kindUndefined:   "Undefined",
	kindNull:        "Null",
	kindBool:        "Boolean",
	kindNumber:      "Number",
	kindBigInt:      "BigInt",
	kindString:      "String",
	kindSymbol:      "Symbol",
	kindError:       "Error",
	kindFunction:    "Function",
	kindArray:       "Array",
	kindDate:        "Date",
	kindMap:         "Map",
	kindSet:         "Set",
	kindArrayBuffer: "ArrayBuffer",
	kindPromise:     "Promise",
	kindProxyValue:  "QJSProxyValue",
}

func rawTag(raw uint64) int32 {
	tag := int32(raw >> tagShift)
	if uint32(tag-tagFirst) >= tagFloat64-tagFirst {
		return tagFloat64
	}

	return tag
}

// floatOffset is RAW_FLOAT64_OFFSET in csrc/qjs.h.
const (
	floatOffset = uint64(0x7ff80000-tagFirst+1) << tagShift
	rawNaN      = math.MaxUint64 - uint64(1-tagFirst)<<tagShift + 1
)

// rawInt returns the raw value of a number. Large numbers are floats.
func rawInt(v int64) uint64 {
	if v == int64(int32(v)) {
		return uint64(uint32(v))
	}

	return math.Float64bits(float64(v)) - floatOffset
}

// rawFloat returns the raw value of a number like JS_NewFloat64. Whole numbers are integers,
// except for -0.
func rawFloat(v float64) uint64 {
	if v >= math.MinInt32 && v <= math.MaxInt32 {
		if whole := int32(v); math.Float64bits(float64(whole)) == math.Float64bits(v) {
			return uint64(uint32(whole))
		}
	}

	if math.IsNaN(v) {
		return rawNaN
	}

	return math.Float64bits(v) - floatOffset
}

func rawBool(v bool) uint64 {
	if v {
		return tagBool<<tagShift | 1
	}

	return tagBool << tagShift
}

// smallInt returns the number that the value has if it is an integer or a boolean. Like a call
// into QuickJS, it panics when the runtime is not usable.
func (v *Value) smallInt() (int32, bool) {
	raw := v.Raw()
	if tag := rawTag(raw); tag != tagInt && tag != tagBool {
		return 0, false
	}

	if failure := v.context.runtime.failure.Load(); failure != nil {
		panic(*failure)
	}

	return int32(raw), true
}

// isRefCounted returns true for values that must be freed.
func isRefCounted(raw uint64) bool {
	return rawTag(raw) < 0
}

// kind returns the type of the value. It does not run any script.
func (v *Value) kind() valueKind {
	switch rawTag(v.Raw()) {
	case tagUndefined:
		return kindUndefined
	case tagNull:
		return kindNull
	case tagBool:
		return kindBool
	case tagInt, tagFloat64:
		return kindNumber
	case tagBigInt, tagShortBigInt:
		return kindBigInt
	case tagString, tagStringRope:
		return kindString
	case tagSymbol:
		return kindSymbol
	case tagObject:
		return v.objectKind()
	default:
		return kindOther
	}
}

func (v *Value) objectKind() valueKind {
	defer runtime.KeepAlive(v)

	r := v.context.runtime

	r.begin()
	defer r.end()

	return valueKind(r.run(r.instance.image.getKind, v.Ctx(), v.Raw()))
}

func (v *Value) isException() bool {
	return v.Raw() == rawException
}

// constructorName returns the name of a class, after a space.
func (v *Value) constructorName() string {
	name, err := v.getProperty("name")
	if err != nil {
		return ""
	}
	defer name.Free()

	if text := name.String(); name.IsString() && text != "" {
		return " " + text
	}

	return ""
}

func (v *Value) ownProperties(list string) ([]OwnProperty, error) {
	defer runtime.KeepAlive(v)

	entries, exception := v.context.runtime.callEntries(list, v.Ctx(), v.Raw())
	if exception != nil {
		defer exception.Free()

		return nil, exception.Exception()
	}

	properties := make([]OwnProperty, len(entries))

	for i, entry := range entries {
		properties[i].isEnumerable = entry.isEnumerable
		properties[i].atom = Atom{
			context: v.context,
			Value:   v.context.NewValue(NewHandle(v.context.runtime, uint64(entry.atom))),
		}
	}

	return properties, nil
}

// getProperty is like GetPropertyStr, but returns the exception as an error.
func (v *Value) getProperty(name string) (*Value, error) {
	value := v.GetPropertyStr(name)
	if value.isException() {
		return nil, v.context.Exception()
	}

	return value, nil
}

// maxEpochMillis is the largest time that a JavaScript Date can have.
const maxEpochMillis = 8.64e15

// epochTime returns the time of a Date, or false if the Date is invalid.
func (v *Value) epochTime() (time.Time, bool) {
	epoch := math.Float64frombits(v.Call("QJS_ToEpochTime", v.Ctx(), v.Raw()).handle.raw)
	if math.IsNaN(epoch) || math.Abs(epoch) > maxEpochMillis {
		return time.Time{}, false
	}

	return time.UnixMilli(int64(epoch)), true
}
