package qjs

import (
	"errors"
	"reflect"
	"runtime"
	"time"
)

const (
	// maxConvertDepth is the maximum nesting of converted values. The limit is the
	// same as in encoding/json.
	maxConvertDepth = 10000
	// maxConvertRetries limits how often a value is converted again because it does
	// not match its original Go type any more.
	maxConvertRetries = 1000
	// maxArrayLen limits the length of converted arrays. A script can create an
	// array of any length without using memory.
	maxArrayLen = 1 << 24
	// maxArrayPrealloc is the largest capacity that is reserved for an array before
	// its elements are known.
	maxArrayPrealloc = 1024
)

var (
	errTooDeep     = errors.New("value is nested too deeply")
	errInvalidDate = errors.New("invalid Date")
)

// goType is the registry entry of a JavaScript object that was created from plain
// Go data. The current content of the object is converted back to this type.
type goType struct {
	reflect.Type
}

// keepsIdentity returns true for the types whose original Go value is returned when
// a script passes the object back. Changes that a script makes are not visible in Go.
func keepsIdentity(v any, rtype reflect.Type) bool {
	switch v.(type) {
	case time.Time, *time.Time:
		return false
	case error:
		return true
	}

	return rtype.Kind() == reflect.Chan || isGoStruct(rtype) && rtype.NumMethod() > 0
}

// needsTypeHint returns true if the Go type of a value can not be derived from the
// JavaScript object and its position. The static type is nil for the outermost value.
func needsTypeHint(v any, static reflect.Type) bool {
	switch v.(type) {
	case map[string]any, []any, []byte, time.Time:
		return false
	}

	return static == nil || static.Kind() == reflect.Interface || IsImplementsJSONUnmarshaler(static)
}

// attachGoValue ties a JavaScript object to the Go value it was created from.
func attachGoValue(c *Context, value *Value, v any, static reflect.Type) {
	if rawTag(value.Raw()) != tagObject {
		return
	}

	rtype := reflect.TypeOf(v)

	var entry any

	switch {
	case rtype.Kind() == reflect.Func || rtype.Implements(ErrRType):
		return // The function and the error have their own reference.
	case keepsIdentity(v, rtype):
		entry = v
	case needsTypeHint(v, static):
		entry = goType{rtype}
	default:
		return
	}

	c.Call("QJS_AttachGoValue", c.Raw(), value.Raw(), c.runtime.registry.Register(entry))
}

// goValue returns the registry entry of the Go value that the object was created from.
func (v *Value) goValue() (any, bool) {
	if rawTag(v.Raw()) != tagObject {
		return nil, false
	}

	id := v.Call("QJS_GetGoValueID", v.Ctx(), v.Raw()).handle.raw

	return v.context.runtime.registry.Get(id)
}

// originalGoValue returns the Go value that the object was created from. The type is
// nil, or the original type of an object that must be converted from its content.
func (v *Value) originalGoValue() (value any, hint reflect.Type, ok bool) {
	entry, ok := v.goValue()
	if !ok {
		return nil, nil, false
	}

	switch entry := entry.(type) {
	case goType:
		return nil, entry.Type, false
	case *goFunction:
		return entry.value, nil, entry.value != nil
	default:
		return entry, nil, true
	}
}

// matchGoType returns the original value as the type that the caller asks for.
func matchGoType[T any](original any, sample T) (any, bool) {
	target := reflect.TypeOf(sample)
	if target == nil {
		_, ok := original.(T)

		return original, ok
	}

	value := reflect.ValueOf(original)
	rtype := value.Type()

	switch {
	case rtype == target:
		return original, true
	case rtype.Kind() == reflect.Pointer && rtype.Elem() == target && !value.IsNil():
		return value.Elem().Interface(), true
	case target.Kind() == reflect.Pointer && target.Elem() == rtype:
		return pointerTo(value).Interface(), true
	case (rtype.Kind() == reflect.Func || rtype.Kind() == reflect.Chan) && rtype.ConvertibleTo(target):
		return value.Convert(target).Interface(), true
	default:
		return nil, false
	}
}

func pointerTo(value reflect.Value) reflect.Value {
	ptr := reflect.New(value.Type())
	ptr.Elem().Set(value)

	return ptr
}

// isNilable returns true for the types that have the value nil.
func isNilable(rtype reflect.Type) bool {
	switch rtype.Kind() {
	case reflect.Pointer, reflect.Slice, reflect.Map, reflect.Func, reflect.Chan, reflect.Interface:
		return true
	default:
		return false
	}
}

// reflectAs returns a converted value as the given type.
func reflectAs(goVal any, target reflect.Type) (reflect.Value, error) {
	if goVal == nil {
		return reflect.Zero(target), nil
	}

	value := reflect.ValueOf(goVal)
	if value.Type().AssignableTo(target) {
		return value, nil
	}

	if value.CanConvert(target) {
		return value.Convert(target), nil
	}

	return value, newInvalidGoTypeErr(GetGoTypeName(target), goVal)
}

// enter must be called before a nested value is converted, and leave after it.
func (tracker *Tracker[T]) enter() error {
	if tracker.depth >= maxConvertDepth {
		return errTooDeep
	}

	tracker.depth++

	return nil
}

func (tracker *Tracker[T]) leave() {
	tracker.depth--
}

// keep returns another reference to the value. It is freed when Go does not use it
// any more.
func (v *Value) keep() *Value {
	defer runtime.KeepAlive(v)

	if !isRefCounted(v.Raw()) {
		return v.context.newValue(v.Raw())
	}

	raw := v.context.runtime.call("QJS_CloneValue", v.Ctx(), v.Raw())

	return v.context.NewValue(newManagedHandle(v.context.runtime, raw))
}

// eachProperty calls fn for the properties that Object.keys returns, until fn
// returns false. The value can be an exception. fn must not keep the values.
func (v *Value) eachProperty(fn func(key, value *Value) bool) error {
	props, err := v.ownProperties("QJS_GetOwnEnumerableNames")
	if err != nil {
		return err
	}

	defer func() {
		for _, prop := range props {
			prop.atom.Free()
		}
	}()

	for _, prop := range props {
		key := prop.atom.ToValue()
		value := v.Call("JS_GetProperty", v.Ctx(), v.Raw(), prop.atom.Raw())
		next := fn(key, value)

		value.Free()
		key.Free()

		if !next {
			break
		}
	}

	return nil
}

// eachEntry calls fn for the entries of an object or a Map, until it returns an error.
func eachEntry(obj ObjectOrMap, fn func(key, value *Value) error) error {
	var err error

	visit := func(key, value *Value) bool {
		if err != nil {
			return false
		}

		if value.isException() {
			err = value.context.Exception()
		} else {
			err = fn(key, value)
		}

		return err == nil
	}

	var listErr error

	switch obj := obj.(type) {
	case *Value:
		listErr = obj.eachProperty(visit)
	case *Map:
		listErr = obj.eachEntry(visit)
	default:
		obj.ForEach(func(key, value *Value) { visit(key, value) })
	}

	if listErr != nil {
		return listErr
	}

	return err
}

// entries returns an array with the values of a Set, or with the keys and values of a
// Map in turn.
func (v *Value) entries() (*Array, error) {
	entries := v.Call("QJS_GetEntries", v.Ctx(), v.Raw())
	if entries.isException() {
		return nil, v.context.Exception()
	}

	return NewArray(entries), nil
}

// eachEntry calls fn for the entries of the Map, until it returns false.
func (m *Map) eachEntry(fn func(key, value *Value) bool) error {
	entries, err := m.entries()
	if err != nil {
		return err
	}
	defer entries.Free()

	next := true
	for i, size := int64(0), entries.Len(); next && i < size; i += 2 {
		key, value := entries.Get(i), entries.Get(i+1)
		next = fn(key, value)

		value.Free()
		key.Free()
	}

	return nil
}
