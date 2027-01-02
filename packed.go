package qjs

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"reflect"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Go reads or creates an object with all its content in one call into QuickJS. The content is a
// packed value, which csrc/convert.c describes.
//
// This is only a faster way for the common types. It gives up when a value is special, does not
// match its type or needs a script. Then the properties are converted one by one, which also
// creates the errors.
const (
	tagPackedArray  = -5
	tagPackedObject = -4
	tagPackedID     = -3
	tagPackedKey    = -2
	tagPackedMore   = 5

	packedEnd   = uint64(tagPackedMore) << tagShift
	packedDate  = packedEnd | 1
	packedBytes = packedEnd | 2
	packedValue = packedEnd | 3

	// maxPackedDepth is the largest nesting in one packed value.
	maxPackedDepth = 64
	// maxPackedSize is the size from which on nested objects are created on their own. The
	// garbage collector can not stop QuickJS in the meantime.
	maxPackedSize = 256 << 10
	// maxExactInt is the largest number for which a float has all integers.
	maxExactInt = 1<<53 - 1
	// maxPackedBuffer is the largest buffer that is kept.
	maxPackedBuffer = 2 * maxPackedSize
)

func packedWord(tag int32, low int) uint64 {
	return uint64(uint32(tag))<<tagShift | uint64(uint32(low))
}

// typeInfo is what the conversions need to know about a type.
type typeInfo struct {
	isError bool
	// unmarshals is true for the types that implement json.Unmarshaler.
	unmarshals bool
	// embedded and fields are the fields of a struct that JavaScript objects have.
	embedded, fields []structField
}

type structField struct {
	index  int
	number int
	name   string
}

var typeInfos sync.Map

func getTypeInfo(rtype reflect.Type) *typeInfo {
	if stored, ok := typeInfos.Load(rtype); ok {
		info, _ := stored.(*typeInfo)

		return info
	}

	info := &typeInfo{isError: rtype.Implements(ErrRType), unmarshals: IsImplementsJSONUnmarshaler(rtype)}

	if rtype.Kind() == reflect.Struct {
		for i := range rtype.NumField() {
			field := rtype.Field(i)
			if !field.IsExported() {
				continue
			}

			if field.Anonymous {
				if field.Tag.Get("json") != "-" {
					info.embedded = append(info.embedded, structField{index: i, name: field.Name})
				}
			} else if name, skip := (*Tracker[uintptr])(nil).getFieldName(field); !skip {
				info.fields = append(info.fields, structField{index: i, name: name})
			}
		}

		// The embedded fields come first.
		for i := range info.embedded {
			info.embedded[i].number = i
		}

		for i := range info.fields {
			info.fields[i].number = len(info.embedded) + i
		}
	}

	typeInfos.Store(rtype, info)

	return info
}

var packedBuffers = sync.Pool{New: func() any { return new([]byte) }}

func putPackedBuffer(buffer *[]byte) {
	if cap(*buffer) <= maxPackedBuffer {
		packedBuffers.Put(buffer)
	}
}

var (
	timeType     = reflect.TypeFor[time.Time]()
	timePtrType  = reflect.TypeFor[*time.Time]()
	bytesType    = reflect.TypeFor[[]byte]()
	anySliceType = reflect.TypeFor[[]any]()
	anyMapType   = reflect.TypeFor[map[string]any]()
	valueType    = reflect.TypeFor[Value]()
	valuePtrType = reflect.TypeFor[*Value]()
	stringType   = reflect.TypeFor[string]()
	boolType     = reflect.TypeFor[bool]()
)

// packing converts Go values to one packed value. The functions return false to give up.
type packing struct {
	c *Context
	// convert converts a value that QuickJS gets as a reference, in the given depth.
	convert func(v any, static reflect.Type, depth int) (*Value, error)
	// track and untrack detect pointers that refer to themselves.
	track   func(ptr uintptr) bool
	untrack func(ptr uintptr)

	data  []byte
	depth int
	// live holds the values that the packed value refers to, and ids the Go values.
	live []*Value
	ids  []uint64
	// keys is the number of names in data. The names of struct fields are there only once.
	keys    int
	structs map[reflect.Type][]int
}

// packGoValue creates an object from a Go value. It returns false if that is not possible.
func (tracker *Tracker[T]) packGoValue(c *Context, v any, static reflect.Type) (*Value, bool) {
	if tracker.simple || tracker.depth+maxPackedDepth > maxConvertDepth || !c.runtime.IsUsable() {
		return nil, false
	}

	rval := reflect.ValueOf(v)
	if !rval.IsValid() || !canPack(rval.Type()) {
		return nil, false
	}

	buffer, _ := packedBuffers.Get().(*[]byte)
	defer putPackedBuffer(buffer)

	p := &packing{
		c: c,
		convert: func(v any, static reflect.Type, depth int) (*Value, error) {
			tracker.depth += depth
			defer func() { tracker.depth -= depth }()

			return tracker.toJsValue(c, v, static)
		},
		track:   func(ptr uintptr) bool { return !tracker.Track(T(ptr)) },
		untrack: func(ptr uintptr) { tracker.UnTrack(T(ptr)) },
		data:    (*buffer)[:0],
	}

	defer func() {
		*buffer = p.data

		for _, value := range p.live {
			value.Free()
		}
	}()

	raw := rawException
	if p.content(rval, static) {
		raw = c.runtime.unpack(p.data)
	}

	if raw == rawException {
		for _, id := range p.ids {
			c.runtime.registry.Unregister(id)
		}

		tracker.simple = true

		return nil, false
	}

	return c.newValue(raw), true
}

func isSimpleKind(kind reflect.Kind) bool {
	return kind == reflect.String || kind >= reflect.Bool && kind <= reflect.Float64 && kind != reflect.Uintptr
}

// canPack returns false for the types whose values are converted on their own.
func canPack(rtype reflect.Type) bool {
	switch rtype.Kind() {
	case reflect.Map, reflect.Slice, reflect.Array, reflect.Struct:
	case reflect.Pointer:
		if rtype.Elem().Kind() != reflect.Struct {
			return false
		}
	default:
		return false
	}

	return rtype != bytesType && rtype != timeType && rtype != timePtrType && !getTypeInfo(rtype).isError
}

// unpack creates the packed value. It returns rawException if it can not be created.
func (r *Runtime) unpack(data []byte) uint64 {
	r.begin()
	defer r.end()

	size := uint64(len(data))
	r.addPacked(data)

	if size <= textSize {
		copy(r.instance.control.text[:], data)

		return r.run(r.instance.image.unpack, r.context.handle.raw, textAddress, size)
	}

	ptr := r.mallocHeld(size)
	if ptr == 0 {
		return rawException
	}

	memory, ok := r.mem.mem.Read(uint32(ptr), uint32(size))
	if !ok {
		panic(ErrIndexOutOfRange)
	}

	copy(memory, data)

	raw := r.run(r.instance.image.unpack, r.context.handle.raw, ptr, size)
	r.freeMemoryHeld(ptr)

	return raw
}

func (p *packing) word(word uint64) { p.data = binary.LittleEndian.AppendUint64(p.data, word) }

func (p *packing) text(text string) {
	p.word(packedWord(tagString, len(text)))
	p.data = append(p.data, text...)
	p.fill()
}

// fill adds zeros up to a whole word.
func (p *packing) fill() {
	var zeros [Uint64ByteSize]byte

	p.data = append(p.data, zeros[:-len(p.data)&(Uint64ByteSize-1)]...)
}

func (p *packing) key(name string) {
	p.text(name)
	p.keys++
}

// reference adds a value that QuickJS already has.
func (p *packing) reference(v any, static reflect.Type) bool {
	value, err := p.convert(v, static, p.depth)
	if err != nil || value == nil {
		return false
	}

	p.add(value)

	return !value.isException()
}

// add adds a reference, which is freed at the end.
func (p *packing) add(value *Value) {
	p.live = append(p.live, value)
	p.word(packedValue)
	p.word(value.Raw())
}

// value adds a nested value.
func (p *packing) value(v any, static reflect.Type) bool {
	switch v := v.(type) {
	case nil:
		p.word(rawNull)
	case string:
		return p.string(v, static)
	case bool:
		p.word(rawBool(v))
	case int:
		p.word(rawInt(int64(v)))
	case int64:
		p.word(rawInt(v))
	case float64:
		p.word(rawFloat(v))
	default:
		return p.content(reflect.ValueOf(v), static)
	}

	return true
}

// content adds a value that is not nil. This function must not be generic, see convertJsKind.
func (p *packing) content(rval reflect.Value, static reflect.Type) bool {
	rtype := rval.Type()
	info := getTypeInfo(rtype)

	if info.isError {
		return p.reference(rval.Interface(), static)
	}

	switch rval.Kind() {
	case reflect.Interface:
		if rval.IsNil() {
			p.word(rawNull)

			return true
		}

		return p.content(rval.Elem(), static)
	case reflect.Bool:
		p.word(rawBool(rval.Bool()))
	case reflect.String:
		return p.string(rval.String(), static)
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64:
		p.word(rawInt(rval.Int()))
	case reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64:
		if rval.Uint() > math.MaxInt64 {
			return p.reference(rval.Interface(), static)
		}

		p.word(rawInt(int64(rval.Uint())))
	case reflect.Float32, reflect.Float64:
		p.word(rawFloat(rval.Float()))
	case reflect.Map, reflect.Slice:
		if rval.IsNil() {
			p.word(rawNull)

			return true
		}

		if rtype == bytesType {
			return p.bytes(rval.Bytes(), static)
		}

		return p.object(rval, rtype, static)
	case reflect.Struct:
		if rtype == timeType {
			date, _ := rval.Interface().(time.Time)

			p.word(packedDate)
			p.word(math.Float64bits(float64(date.UnixMilli())))

			return true
		}

		return p.object(rval, rtype, static)
	case reflect.Array:
		return p.object(rval, rtype, static)
	case reflect.Pointer:
		if rval.IsNil() {
			p.word(rawNull)

			return true
		}

		if isSimpleKind(rtype.Elem().Kind()) {
			return p.content(rval.Elem(), static)
		}

		if !canPack(rtype) {
			return p.reference(rval.Interface(), static)
		}

		ptr := rval.Pointer()
		if !p.track(ptr) {
			return false
		}
		defer p.untrack(ptr)

		return p.object(rval, rtype, static)
	default:
		return p.reference(rval.Interface(), static)
	}

	return true
}

// maxPackedText is the size from which on strings and bytes are not copied to the buffer.
const maxPackedText = 16 << 10

func (p *packing) string(text string, static reflect.Type) bool {
	if len(text) > maxPackedText {
		return p.reference(text, static)
	}

	p.text(text)

	return true
}

func (p *packing) bytes(data []byte, static reflect.Type) bool {
	if len(data) > maxPackedText {
		return p.reference(data, static)
	}

	p.word(packedBytes)
	p.word(uint64(len(data)))
	p.data = append(p.data, data...)
	p.fill()

	return true
}

// object adds a map, a slice, an array, a struct or a pointer to a struct.
func (p *packing) object(rval reflect.Value, rtype reflect.Type, static reflect.Type) bool {
	if p.depth > 0 && (p.depth >= maxPackedDepth || len(p.data) > maxPackedSize) {
		// It gets a packed value of its own.
		if rtype.Kind() == reflect.Pointer {
			ptr := rval.Pointer()

			p.untrack(ptr)

			defer p.track(ptr)
		}

		return p.reference(rval.Interface(), static)
	}

	p.depth++
	defer func() { p.depth-- }()

	hasMethods := isGoStruct(rtype) && rtype.NumMethod() > 0

	// See attachGoValue.
	switch {
	case hasMethods:
		p.id(rval.Interface())
	case rtype == anyMapType || rtype == anySliceType:
	case static == nil || static.Kind() == reflect.Interface || getTypeInfo(static).unmarshals:
		p.id(goType{rtype})
	}

	switch rtype.Kind() {
	case reflect.Slice, reflect.Array:
		return p.array(rval, rtype)
	case reflect.Map:
		return p.mapping(rval, rtype)
	}

	p.word(packedWord(tagPackedObject, 0))

	element := rval
	if rtype.Kind() == reflect.Pointer {
		element = rval.Elem()
	}

	if !p.fields(element) || hasMethods && !p.methods(rval, rtype) {
		return false
	}

	p.word(packedEnd)

	return true
}

func (p *packing) id(entry any) {
	id := p.c.runtime.registry.Register(entry)
	p.ids = append(p.ids, id)
	p.word(packedWord(tagPackedID, 0))
	p.word(id)
}

func (p *packing) array(rval reflect.Value, rtype reflect.Type) bool {
	p.word(packedWord(tagPackedArray, 0))

	if rtype == anySliceType {
		items, _ := rval.Interface().([]any)
		for _, item := range items {
			if !p.value(item, rtype.Elem()) {
				return false
			}
		}
	} else {
		for i := range rval.Len() {
			if !p.content(rval.Index(i), rtype.Elem()) {
				return false
			}
		}
	}

	p.word(packedEnd)

	return true
}

func (p *packing) mapping(rval reflect.Value, rtype reflect.Type) bool {
	p.word(packedWord(tagPackedObject, 0))

	if rtype == anyMapType {
		items, _ := rval.Interface().(map[string]any)
		if p.c.runtime.needsOrder(len(items)) {
			return p.ordered(rval, rtype)
		}

		for key, item := range items {
			p.key(key)

			if !p.value(item, rtype.Elem()) {
				return false
			}
		}
	} else {
		if p.c.runtime.needsOrder(rval.Len()) {
			return p.ordered(rval, rtype)
		}

		for iter := rval.MapRange(); iter.Next(); {
			p.key(keyText(iter.Key()))

			if !p.content(iter.Value(), rtype.Elem()) {
				return false
			}
		}
	}

	p.word(packedEnd)

	return true
}

// ordered adds the content of a map in the order of its keys.
func (p *packing) ordered(rval reflect.Value, rtype reflect.Type) bool {
	for _, key := range orderedKeys(rval) {
		p.key(keyText(key))

		if !p.content(rval.MapIndex(key), rtype.Elem()) {
			return false
		}
	}

	p.word(packedEnd)

	return true
}

func orderedKeys(rval reflect.Value) []reflect.Value {
	keys := rval.MapKeys()
	slices.SortFunc(keys, func(a, b reflect.Value) int { return strings.Compare(keyText(a), keyText(b)) })

	return keys
}

func keyText(key reflect.Value) string {
	if key.Kind() == reflect.String {
		return key.String()
	}

	return fmt.Sprintf("%v", key.Interface())
}

// fields adds the fields of a struct like addStructFieldsToObject.
func (p *packing) fields(rval reflect.Value) bool {
	rtype := rval.Type()
	info := getTypeInfo(rtype)

	names := p.structs[rtype]
	if names == nil {
		if p.structs == nil {
			p.structs = map[reflect.Type][]int{}
		}

		names = make([]int, len(info.embedded)+len(info.fields))
		p.structs[rtype] = names
	}

	for i := range info.embedded {
		field := &info.embedded[i]

		embedded := rval.Field(field.index)
		if embedded.Kind() == reflect.Pointer {
			embedded = embedded.Elem()
		}

		switch embedded.Kind() {
		case reflect.Invalid:
			continue
		case reflect.Struct:
			if !p.fields(embedded) {
				return false
			}
		default:
			p.field(field, names)

			if !p.content(embedded, embedded.Type()) {
				return false
			}
		}
	}

	for i := range info.fields {
		field := &info.fields[i]
		p.field(field, names)

		value := rval.Field(field.index)
		if !p.content(value, value.Type()) {
			return false
		}
	}

	return true
}

// field adds the name of a field. Names has the number of the key after the one of each field.
func (p *packing) field(field *structField, names []int) {
	if number := names[field.number]; number > 0 {
		p.word(packedWord(tagPackedKey, number-1))

		return
	}

	p.key(field.name)
	names[field.number] = p.keys
}

func (p *packing) methods(rval reflect.Value, rtype reflect.Type) bool {
	for i := range rtype.NumMethod() {
		method, err := FuncToJS(p.c, rval.Method(i).Interface())
		if err != nil {
			return false
		}

		p.key(rtype.Method(i).Name)
		p.add(method)
	}

	return true
}

// unpacking converts a packed value to Go. The functions return false to give up.
type unpacking struct {
	tracker *Tracker[uint64]
	c       *Context
	data    []byte
	pos     int
	keys    []string

	// The length and the number of elements, and the ID of an array. isArray is false for other
	// values.
	isArray       bool
	length, count int
	id            uint64

	buffer *[]byte
}

// pack reads an object, or the elements of an array from start. It returns nil if that is not
// possible.
func (v *Value) pack(tracker *Tracker[uint64], start int) *unpacking {
	const header = 3 * Uint64ByteSize

	r := v.context.runtime

	r.begin()
	defer r.end()

	result := r.run(r.instance.image.pack, v.Ctx(), v.Raw(), uint64(start))
	if result == 0 {
		return nil
	}

	memory := r.instance.control.args[1]
	buffer, _ := packedBuffers.Get().(*[]byte)
	*buffer = append((*buffer)[:0], r.resultHeld(result)...)
	r.freeMemoryHeld(memory)

	p := &unpacking{tracker: tracker, c: v.context, data: *buffer, buffer: buffer, pos: header}
	if size := p.at(1); size != math.MaxUint64 {
		p.isArray = true
		// The length of an array can be too large for an int with 32 bits.
		p.length, p.count = int(min(size>>tagShift, math.MaxInt32)), int(uint32(size))
		p.id = p.at(2)
	}

	return p
}

// close frees the references that QuickJS has passed.
func (p *unpacking) close() {
	for position := p.at(0); position != 0; position = p.at(int(position)/Uint64ByteSize + 1) {
		p.c.runtime.FreeJsValue(p.at(int(position) / Uint64ByteSize))
	}

	putPackedBuffer(p.buffer)
}

func (p *unpacking) at(index int) uint64 {
	return binary.LittleEndian.Uint64(p.data[index*Uint64ByteSize:])
}

// errNotPacked tells that a value must be converted without a packed value.
var errNotPacked = errors.New("not a packed value")

// unpackJsValue converts an object or an array to the target type, or to the type that fits best if
// the target is nil. It returns errNotPacked if that is not possible.
func unpackJsValue(tracker *Tracker[uint64], input *Value, target reflect.Type) (any, error) {
	if tracker.simple || tracker.depth+maxPackedDepth > maxConvertDepth || !canUnpack(target) {
		return nil, errNotPacked
	}

	p := input.pack(tracker, 0)
	if p == nil {
		return nil, errNotPacked
	}

	if p.isArray {
		return unpackArray(p, input, target)
	}
	defer p.close()

	if p.isLive() {
		return nil, errNotPacked
	}

	if target == nil {
		if value, ok := p.any(); ok {
			return value, nil
		}
	} else if value := reflect.New(target).Elem(); p.into(value) {
		return value.Interface(), nil
	}

	tracker.simple = true

	return nil, errNotPacked
}

// canUnpack returns false for the types that are never read from a packed value.
func canUnpack(target reflect.Type) bool {
	if target == nil {
		return true
	}

	for target.Kind() == reflect.Pointer {
		target = target.Elem()
	}

	switch target.Kind() {
	case reflect.Map, reflect.Slice, reflect.Array, reflect.Struct:
		return target != valueType
	default:
		return false
	}
}

// unpackArray converts an array in parts, because it can be long. An element that is special is
// converted on its own. It closes p.
func unpackArray(p *unpacking, input *Value, target reflect.Type) (_ any, err error) {
	defer func() {
		if p != nil {
			p.close()
		}
	}()

	tracker, length := p.tracker, p.length
	target, hinted := p.arrayType(target)

	isSlice := target.Kind() == reflect.Slice
	if !isSlice && (target.Kind() != reflect.Array || length > target.Len()) || length > maxArrayLen {
		return nil, errNotPacked
	}

	// The elements can contain the array.
	var ct CircularTracker[uint64]
	defer ct.cleanup()

	if ct.trackValue(tracker, input) != nil {
		return nil, errNotPacked
	}

	result := reflect.New(target).Elem()
	if isSlice {
		result.Set(reflect.MakeSlice(target, 0, min(length, max(p.count, maxArrayPrealloc))))
	}

	for i := 0; i < length; {
		if p == nil && !tracker.simple {
			p = input.pack(tracker, i)
		}

		if p != nil {
			count := min(p.count, length-i)
			if isSlice {
				result = growTo(result, i+count, length)
			}

			if p.part(result, i, count) {
				i += count
			}

			p = nil

			if count > 0 {
				continue
			}
		}

		if isSlice {
			result = growTo(result, i+1, length)
		}

		if err := convertElement(tracker, input, i, result.Index(i)); err != nil {
			if hinted {
				err = errNotPacked // It can still have another type.
			}

			return nil, err
		}

		i++
	}

	return result.Interface(), nil
}

// part sets count elements of an array and closes p. After a failure the tracker does not use
// packed values any more.
func (p *unpacking) part(target reflect.Value, start, count int) bool {
	defer p.close()

	if !p.elements(target, start, count) {
		p.tracker.simple = true

		return false
	}

	return true
}

// arrayType returns the type to create. Without a target it is the type that the array was created
// from, and hinted is true.
func (p *unpacking) arrayType(target reflect.Type) (_ reflect.Type, hinted bool) {
	if target != nil {
		return target, false
	}

	entry, _ := p.c.runtime.registry.Get(p.id)
	if hint, ok := entry.(goType); ok {
		return hint.Type, true
	}

	return anySliceType, false
}

// growTo returns the slice with the given length.
func growTo(slice reflect.Value, length, maxLength int) reflect.Value {
	if length > slice.Cap() {
		grown := reflect.New(slice.Type()).Elem()
		grown.Set(reflect.MakeSlice(slice.Type(), length, min(maxLength, max(length, 2*slice.Cap()))))
		reflect.Copy(grown, slice)

		return grown
	}

	slice.SetLen(length)

	return slice
}

// convertElement converts one element of an array without a packed value. The errors are those of
// JsArrayToGoConverter.
func convertElement(tracker *Tracker[uint64], array *Value, index int, target reflect.Value) error {
	element := array.GetPropertyIndex(int64(index))
	defer element.Free()

	converted, err := toGoValue(tracker, element, reflect.Zero(target.Type()).Interface())
	if err != nil {
		return newJsToGoErr(array, err, fmt.Sprintf("array/set element at index %d", index))
	}

	result, err := reflectAs(converted, target.Type())
	if err != nil {
		return err
	}

	target.Set(result)

	return nil
}

func convertInto(tracker *Tracker[uint64], value *Value, target reflect.Value) bool {
	converted, err := toGoValue(tracker, value, reflect.Zero(target.Type()).Interface())
	if err != nil {
		return false
	}

	result, err := reflectAs(converted, target.Type())
	if err != nil {
		return false
	}

	target.Set(result)

	return true
}

func (p *unpacking) next() uint64 {
	word := binary.LittleEndian.Uint64(p.data[p.pos:])
	p.pos += Uint64ByteSize

	return word
}

func (p *unpacking) peek() uint64 { return binary.LittleEndian.Uint64(p.data[p.pos:]) }

// isLive returns true if the next value is a reference.
func (p *unpacking) isLive() bool {
	switch rawTag(p.peek()) {
	case tagObject, tagBigInt, tagShortBigInt:
		return true
	default:
		return false
	}
}

func (p *unpacking) live() *Value {
	raw := p.next()
	p.pos += Uint64ByteSize

	return p.c.newValue(raw)
}

func (p *unpacking) text(word uint64) string {
	size := int(uint32(word))
	text := string(p.data[p.pos : p.pos+size])
	p.pos += (size + Uint64ByteSize - 1) &^ (Uint64ByteSize - 1)

	return text
}

func (p *unpacking) key() string {
	word := p.next()
	if rawTag(word) == tagPackedKey {
		return p.keys[uint32(word)]
	}

	key := p.text(word)
	p.keys = append(p.keys, key)

	return key
}

// any returns the next value as the type that fits best. This function and into must not be
// generic, see convertJsKind.
func (p *unpacking) any() (any, bool) {
	if p.isLive() {
		value, err := toGoValue[any](p.tracker, p.live())

		return value, err == nil
	}

	word := p.next()

	if rawTag(word) == tagPackedID {
		entry, _ := p.c.runtime.registry.Get(p.next())
		if hint, ok := entry.(goType); ok {
			value := reflect.New(hint.Type).Elem()
			if !p.into(value) {
				return nil, false
			}

			return value.Interface(), true
		}

		word = p.next()
	}

	low := int(uint32(word))

	switch rawTag(word) {
	case tagNull, tagUndefined:
		return nil, true
	case tagBool:
		return low != 0, true
	case tagInt:
		return int64(int32(low)), true
	case tagFloat64:
		return wholeOrFloat(word)
	case tagString:
		return p.text(word), true
	case tagPackedArray:
		items := make([]any, low)
		for i := range items {
			var ok bool
			if items[i], ok = p.any(); !ok {
				return nil, false
			}
		}

		return items, true
	case tagPackedObject:
		items := make(map[string]any, low)
		for range low {
			key := p.key()

			value, ok := p.any()
			if !ok {
				return nil, false
			}

			items[key] = value
		}

		return items, true
	default:
		return nil, false
	}
}

// into sets the target to the next value.
func (p *unpacking) into(target reflect.Value) bool {
	rtype := target.Type()
	if rtype == valuePtrType || rtype == valueType {
		return false // Go needs the JavaScript value.
	}

	if p.isLive() {
		return convertInto(p.tracker, p.live(), target)
	}

	kind := rtype.Kind()
	if kind == reflect.Interface {
		value, ok := p.any()
		if !ok || rtype.NumMethod() > 0 {
			return false
		}

		if value != nil {
			target.Set(reflect.ValueOf(value))
		}

		return true
	}

	// The type of the target is more important than the original type.
	if rawTag(p.peek()) == tagPackedID {
		p.pos += 2 * Uint64ByteSize
	}

	word := p.peek()
	tag := rawTag(word)

	if tag == tagNull || tag == tagUndefined {
		p.pos += Uint64ByteSize

		return isNilable(rtype)
	}

	if kind == reflect.Pointer {
		element := reflect.New(rtype.Elem())
		if !p.into(element.Elem()) {
			return false
		}

		target.Set(element)

		return true
	}

	p.pos += Uint64ByteSize

	switch tag {
	case tagBool:
		if kind != reflect.Bool {
			return false
		}

		target.SetBool(uint32(word) != 0)
	case tagString:
		if kind != reflect.String {
			return false
		}

		target.SetString(p.text(word))
	case tagInt, tagFloat64:
		return setNumber(target, kind, word)
	case tagPackedArray:
		return p.array(target, rtype, int(uint32(word)))
	case tagPackedObject:
		return p.object(target, rtype, int(uint32(word)))
	default:
		return false
	}

	return true
}

// setNumber sets a number that fits into the type.
func setNumber(target reflect.Value, kind reflect.Kind, raw uint64) bool {
	number := rawNumber(raw)

	switch kind {
	case reflect.Float64, reflect.Float32:
		if math.IsNaN(number) || math.IsInf(number, 0) || target.OverflowFloat(number) {
			return false
		}

		target.SetFloat(number)
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64:
		// A number between two integers must be smaller than the largest one.
		if !(math.Abs(number) <= maxExactInt) ||
			target.OverflowInt(int64(math.Ceil(number))) || target.OverflowInt(int64(math.Floor(number))) {
			return false
		}

		target.SetInt(int64(number))
	case reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64:
		if !(number >= 0 && number <= maxExactInt) || target.OverflowUint(uint64(math.Ceil(number))) {
			return false
		}

		target.SetUint(uint64(number))
	default:
		return false
	}

	return true
}

func (p *unpacking) array(target reflect.Value, rtype reflect.Type, count int) bool {
	switch rtype.Kind() {
	case reflect.Slice:
		target.Set(reflect.MakeSlice(rtype, count, count))
	case reflect.Array:
		if count > rtype.Len() {
			return false
		}
	default:
		return false
	}

	return p.elements(target, 0, count)
}

// elements sets count elements of a slice or an array.
func (p *unpacking) elements(target reflect.Value, start, count int) bool {
	if target.Type() == anySliceType {
		items, _ := target.Interface().([]any)

		for i := range count {
			var ok bool
			if items[start+i], ok = p.any(); !ok {
				return false
			}
		}

		return true
	}

	for i := range count {
		if !p.into(target.Index(start + i)) {
			return false
		}
	}

	return true
}

func (p *unpacking) object(target reflect.Value, rtype reflect.Type, count int) bool {
	switch rtype.Kind() {
	case reflect.Struct:
		return p.structure(target, rtype, count)
	case reflect.Map:
	default:
		return false
	}

	keyType := rtype.Key()
	if keyType.Kind() != reflect.String {
		return false
	}

	target.Set(reflect.MakeMapWithSize(rtype, count))

	value := reflect.New(rtype.Elem()).Elem()

	for range count {
		key := reflect.ValueOf(p.key())
		if keyType != stringType {
			key = key.Convert(keyType)
		}

		value.SetZero()

		if !p.into(value) {
			return false
		}

		target.SetMapIndex(key, value)
	}

	return true
}

// structure sets the fields of a struct like processObjectFields.
func (p *unpacking) structure(target reflect.Value, rtype reflect.Type, count int) bool {
	fields := getFieldMap(rtype)

	for range count {
		info, ok := fields[p.key()]
		tag := rawTag(p.peek())

		if !ok || tag == tagNull || tag == tagUndefined {
			p.skip()

			continue
		}

		field := getFieldValue(target, info.indices)
		if !field.IsValid() || !field.CanSet() {
			p.skip()

			continue
		}

		if !p.field(field, info) {
			return false
		}
	}

	return true
}

// field sets a field of a struct like setFieldValue.
func (p *unpacking) field(target reflect.Value, info FieldPath) bool {
	if p.isLive() {
		return setFieldValue(p.tracker, target, p.live(), info) == nil
	}

	rtype := info.field.Type
	if rtype.Kind() == reflect.Interface || !getTypeInfo(rtype).unmarshals {
		return p.into(target)
	}

	// An object that was created from this type has the structure of the type, not of its JSON.
	if rawTag(p.peek()) == tagPackedID {
		entry, _ := p.c.runtime.registry.Get(binary.LittleEndian.Uint64(p.data[p.pos+Uint64ByteSize:]))

		return entry == goType{rtype} && p.into(target)
	}

	var text string

	word := p.next()

	switch rawTag(word) {
	case tagBool:
		text = strconv.FormatBool(uint32(word) != 0)
	case tagInt:
		text = strconv.Itoa(int(int32(word)))
	case tagString:
		text = p.text(word)
		if !isSimpleJSON(text) {
			return false
		}

		text = `"` + text + `"`
	default:
		return false
	}

	return unmarshalField(target, rtype, text) == nil
}

// isSimpleJSON returns true if the text is the same in a JSON string.
func isSimpleJSON(text string) bool {
	for _, char := range []byte(text) {
		if char < ' ' || char > '~' || char == '"' || char == '\\' {
			return false
		}
	}

	return true
}

// unmarshalField sets a field whose type implements json.Unmarshaler.
func unmarshalField(target reflect.Value, rtype reflect.Type, text string) error {
	isPointer := rtype.Kind() == reflect.Pointer

	value := reflect.New(rtype)
	if isPointer {
		value = reflect.New(rtype.Elem())
	}

	unmarshaler, _ := value.Interface().(json.Unmarshaler)
	if err := unmarshaler.UnmarshalJSON([]byte(text)); err != nil {
		return err //nolint:wrapcheck // The caller adds the field.
	}

	if !isPointer {
		value = value.Elem()
	}

	target.Set(value)

	return nil
}

func (p *unpacking) skip() {
	if p.isLive() {
		p.live()

		return
	}

	word := p.next()
	if rawTag(word) == tagPackedID {
		p.pos += Uint64ByteSize
		word = p.next()
	}

	count := int(uint32(word))

	switch rawTag(word) {
	case tagString:
		p.pos += (count + Uint64ByteSize - 1) &^ (Uint64ByteSize - 1)
	case tagPackedArray:
		for range count {
			p.skip()
		}
	case tagPackedObject:
		for range count {
			p.key()
			p.skip()
		}
	}
}

// rawNumber returns the number of a raw value.
func rawNumber(raw uint64) float64 {
	if rawTag(raw) == tagFloat64 {
		return math.Float64frombits(raw + floatOffset)
	}

	return float64(int32(raw))
}

// wholeOrFloat returns a float as an int64 if it is a whole number. There is no result for NaN and
// infinite numbers.
func wholeOrFloat(raw uint64) (any, bool) {
	number := rawNumber(raw)

	switch {
	case math.IsNaN(number) || math.IsInf(number, 0):
		return nil, false
	case isFloatWholeNumber(number):
		return int64(number), true
	default:
		return number, true
	}
}

// simpleGoValue converts a number, a string or a boolean to the target type, or to the type that
// fits best if the target is nil. It returns false for other values and types.
func (v *Value) simpleGoValue(target reflect.Type) (any, bool) {
	raw := v.Raw()

	switch rawTag(raw) {
	case tagInt, tagFloat64, tagBool:
		if failure := v.context.runtime.failure.Load(); failure != nil {
			panic(*failure)
		}
	case tagString, tagStringRope:
		if target == nil || target == stringType {
			return v.String(), true
		}

		return nil, false
	default:
		return nil, false
	}

	switch {
	case rawTag(raw) == tagBool:
		return int32(raw) != 0, target == nil || target == boolType
	case target == nil && rawTag(raw) == tagInt:
		return int64(int32(raw)), true
	case target == nil:
		return wholeOrFloat(raw)
	case target.PkgPath() != "":
		return nil, false
	}

	number := rawNumber(raw)

	switch target.Kind() {
	case reflect.Int:
		return int(number), math.Abs(number) <= math.MaxInt32
	case reflect.Int32:
		return int32(number), math.Abs(number) <= math.MaxInt32
	case reflect.Int64:
		return int64(number), math.Abs(number) <= maxExactInt
	case reflect.Uint32:
		return uint32(number), number >= 0 && number <= math.MaxInt32
	case reflect.Uint64:
		return uint64(number), number >= 0 && number <= maxExactInt
	case reflect.Float64:
		return number, !math.IsNaN(number) && !math.IsInf(number, 0)
	default:
		return nil, false
	}
}

// simpleJsValue creates the value for the types that no tracker is needed for.
func (c *Context) simpleJsValue(v any) *Value {
	switch v := v.(type) {
	case nil:
		return c.NewNull()
	case string:
		return c.NewString(v)
	case bool:
		return c.NewBool(v)
	case int:
		return c.NewInt64(int64(v))
	case int32:
		return c.NewInt32(v)
	case int64:
		return c.NewInt64(v)
	case float64:
		return c.NewFloat64(v)
	default:
		return nil
	}
}
