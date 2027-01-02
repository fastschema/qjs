package qjs

import (
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"reflect"
	"runtime"
	"time"
)

// ToGoValue converts a JavaScript value to a Go value.
//
// An object that ToJsValue created is converted back to its original Go type, with
// the changes that scripts made. If the content does not match the type any more, the
// result has the type that the object would have without Go, such as map[string]any.
// Structs with exported methods, errors, channels and functions are returned as the
// original Go value, without the changes.
func ToGoValue[T any](input *Value, samples ...T) (v T, err error) {
	defer recoverFailure(nil, &err)
	defer runtime.KeepAlive(input)

	return toGoValue(NewTracker[uint64](), input, samples...)
}

func toGoValue[T any](
	tracker *Tracker[uint64],
	input *Value,
	samples ...T,
) (v T, err error) {
	_, sample := createTemp(samples...)

	switch any(sample).(type) {
	case *Value:
		tvv, _ := any(tracker.valueForGo(input)).(T)

		return tvv, nil
	case Value:
		tv, _ := any(*tracker.valueForGo(input)).(T)

		return tv, nil
	}

	if err := tracker.enter(); err != nil {
		return v, err
	}
	defer tracker.leave()

	target := reflect.TypeOf(sample)

	if goVal, ok := input.simpleGoValue(target); ok {
		v, _ = goVal.(T)

		return v, nil
	}

	if rawTag(input.Raw()) == tagObject {
		goVal, err := unpackJsValue(tracker, input, target)
		if err == nil {
			v, _ = goVal.(T)

			return v, nil
		}

		if !errors.Is(err, errNotPacked) {
			tracker.failed = tracker.failed || target == nil

			return processTempValue("ToGoValue", nil, err, sample)
		}
	}

	temp, err := convertJsValue(tracker, input, sample)

	return processTempValue("ToGoValue", temp, err, sample)
}

// valueForGo returns the value for a Go variable of type Value. The values inside of
// objects and arrays are freed after the conversion, so Go needs its own reference.
func (tracker *Tracker[T]) valueForGo(input *Value) *Value {
	if tracker.depth == 0 {
		return input
	}

	return input.keep()
}

// convertJsValue converts a value to the type of the sample, if it is not nil.
// The result can have a different type when the value does not match.
func convertJsValue[T any](tracker *Tracker[uint64], input *Value, sample T) (temp any, err error) {
	kind := input.kind()
	if kind == kindProxyValue {
		temp, _ = input.goValue()

		return temp, nil
	}

	original, hint, ok := input.originalGoValue()
	if ok {
		if temp, ok := matchGoType(original, sample); ok {
			return temp, nil
		}
	}

	if target := reflect.TypeOf(sample); target != nil {
		// Convert the value that the pointer refers to.
		if target.Kind() == reflect.Pointer && !isGoStruct(target) && !IsNumericType(target) &&
			kind != kindNull && kind != kindUndefined {
			elem, err := toGoValue(tracker, input, reflect.Zero(target.Elem()).Interface())
			if err != nil {
				return nil, err
			}

			value, err := reflectAs(elem, target.Elem())
			if err != nil {
				return nil, err
			}

			return pointerTo(value.Convert(target.Elem())).Interface(), nil
		}

		return convertJsKind(tracker, input, kind, sample)
	}

	// Convert the object back to its original type, unless a script has changed it too
	// much.
	if hint != nil && tracker.retries < maxConvertRetries {
		temp, err := toGoValue(tracker, input, reflect.Zero(hint).Interface())
		if err == nil || tracker.failed || errors.Is(err, errTooDeep) {
			return temp, err
		}

		tracker.retries++
	}

	if temp, err = convertJsKind(tracker, input, kind, sample); err != nil {
		tracker.failed = true
	}

	return temp, err
}

// convertJsKind converts a value of the given kind to the type of the sample, if it
// is not nil.
//
// This function must not be generic. When two packages compile the same generic
// function, Go 1.22.0 can link the code of one copy with the jump table of the other
// one, and a large switch then runs the wrong case. Go 1.22.1 fixed this.
func convertJsKind(
	tracker *Tracker[uint64],
	input *Value,
	kind valueKind,
	sample any,
) (any, error) {
	if input.isException() {
		return nil, input.context.Exception()
	}

	switch kind {
	case kindString:
		return jsStringToGo(input, sample)
	case kindBigInt:
		return JsBigIntToGo(input, sample)
	case kindNumber:
		return JsNumberToGo(input, sample)
	case kindBool:
		return input.Bool(), nil
	case kindError:
		return input.Exception(), nil
	case kindNull, kindUndefined:
		return nil, nil
	case kindSymbol:
		return nil, errors.New("unsupported type: Symbol")
	case kindFunction:
		return jsFuncToGo(input, sample)
	case kindDate:
		return JsTimeToGo(input)
	case kindRegExp:
		return input.String(), nil
	case kindArrayBuffer:
		return JsArrayBufferToGo(input)
	case kindTypedArray, kindDataView:
		return JsTypedArrayToGo(input)
	case kindSet:
		return jsSetToGoWithContext(tracker, input, sample)
	case kindArray:
		return jsArrayToGoWithContext(tracker, input, sample)
	default:
		return jsObjectToGo(tracker, input, sample)
	}
}

// JsNumberToGo converts JavaScript numbers to Go numeric types.
func JsNumberToGo[T any](input *Value, samples ...T) (v T, err error) {
	temp, sample := createTemp(samples...)

	defer func() {
		v, err = processTempValue("JsNumberToGo", temp, err, sample)
	}()

	if input.IsBigInt() {
		temp, err = JsBigIntToGo(input, sample)

		return v, err
	}

	if err := canConvertToGoNumber(input); err != nil {
		return v, err
	}

	floatVal := input.Float64()

	targetType := reflect.TypeOf(sample)
	if targetType == nil || targetType.Kind() == reflect.Interface {
		// Prefer int64 for whole numbers
		if isFloatWholeNumber(floatVal) {
			temp = int64(floatVal)
		} else {
			temp = floatVal
		}

		return v, err
	}

	if IsNumericType(targetType) {
		converter := NewJsNumericToGoConverter(targetType)
		temp, err = converter.Convert(floatVal)

		return v, err
	}

	return v, newInvalidGoTypeErr("numeric type", sample)
}

// JsArrayToGo handles conversion of JavaScript Array objects to Go types.
func JsArrayToGo[T any](input *Value, samples ...T) (T, error) {
	return NewJsArrayToGoConverter(input, samples...).Convert()
}

// JsBigIntToGo converts a JS BigInt into the Go *big.Int/big.Int.
func JsBigIntToGo[T any](input *Value, samples ...T) (v T, err error) {
	temp, sample := createTemp(samples...)

	defer func() {
		v, err = processTempValue("JsBigIntToGo", temp, err, sample)
	}()

	bigInt := input.BigInt()
	if bigInt == nil {
		return v, newJsToGoErr(input, nil, "BigInt")
	}

	switch any(sample).(type) {
	case *big.Int:
		temp = bigInt
	case big.Int:
		temp = *bigInt
	default:
		return v, newInvalidGoTypeErr("*big.Int/big.Int", sample)
	}

	return v, err
}

// JsTimeToGo converts a JS Date object into a time.Time value.
func JsTimeToGo(input *Value) (time.Time, error) {
	if !input.IsDate() {
		return time.Time{}, fmt.Errorf("cannot call getTime on JS value '%s'", input.String())
	}

	t, ok := input.epochTime()
	if !ok {
		return time.Time{}, errInvalidDate
	}

	return t.UTC(), nil
}

// JsArrayBufferToGo converts an ArrayBuffer to a []byte.
func JsArrayBufferToGo(input *Value) ([]byte, error) {
	if !input.IsByteArray() {
		return nil, ErrNotArrayBuffer
	}

	return input.ToByteArray(), nil
}

// JsTypedArrayToGo return the underlying byte slice from a TypedArray/DataView.
func JsTypedArrayToGo(input *Value) ([]byte, error) {
	buffer, err := input.getProperty("buffer")
	if err != nil {
		return nil, err
	}
	defer buffer.Free()

	if buffer.IsUndefined() || buffer.IsNull() {
		return nil, ErrMissingBufferProperty
	}

	if !buffer.IsByteArray() {
		return nil, ErrNotByteArray
	}

	// A script can define these properties with any value.
	var bounds [2]int64

	for i, name := range []string{"byteOffset", "byteLength"} {
		value, err := input.getProperty(name)
		if err != nil {
			return nil, err
		}

		if value.IsNumber() {
			bounds[i] = value.Int64()
		}

		value.Free()
	}

	offset, length := bounds[0], bounds[1]
	fullBytes := buffer.ToByteArray()
	size := int64(len(fullBytes))

	if offset < 0 || length < 0 || offset > size || length > size-offset {
		return nil, newMaxLengthExceededErr(uint(length), size, 0)
	}

	return fullBytes[offset : offset+length], nil
}

// JsSetToGo converts JavaScript Set to Go types.
func JsSetToGo[T any](input *Value, samples ...T) (v T, err error) {
	return jsSetToGoWithContext(NewTracker[uint64](), input, samples...)
}

func jsSetToGoWithContext[T any](
	tracker *Tracker[uint64],
	input *Value,
	samples ...T,
) (v T, err error) {
	if !input.IsSet() {
		return v, newJsToGoErr(input, nil, "Set")
	}

	var ct CircularTracker[uint64]
	defer ct.cleanup()

	if err := ct.trackValue(tracker, input); err != nil {
		return v, err
	}

	arrayVal, err := input.entries()
	if err != nil {
		return v, err
	}
	defer arrayVal.Free()

	return jsArrayToGoWithContext(tracker, arrayVal.Value, samples...)
}

func jsArrayToGoWithContext[T any](
	tracker *Tracker[uint64],
	input *Value,
	samples ...T,
) (T, error) {
	_, sample := createTemp(samples...)

	return (&JsArrayToGoConverter[T]{
		tracker:    tracker,
		input:      input,
		sample:     sample,
		targetType: reflect.TypeOf(sample),
	}).Convert()
}

func mapEntryToGoWithContext(
	ctx *Tracker[uint64],
	jsKey, jsValue *Value,
	goKeyType, goValueType reflect.Type,
) (k, v reflect.Value, err error) {
	keySample := reflect.New(goKeyType).Elem().Interface()

	goKeyFromJs, keyErr := toGoValue(ctx, jsKey, keySample)
	if keyErr != nil {
		return k, v, newJsToGoErr(jsKey, keyErr, "map key")
	}

	// The keys of an object are strings.
	if goKeyType.Kind() == reflect.Bool && jsKey.IsString() {
		goKeyFromJs = jsKey.String() == "true"
	}

	if k, err = reflectAs(goKeyFromJs, goKeyType); err != nil {
		return k, v, newJsToGoErr(jsKey, err, "map key")
	}

	// Objects from Go can not be used as a key if they contain a slice or a map.
	if !k.Comparable() {
		return k, v, newJsToGoErr(jsKey, nil, "map key")
	}

	valueSample := reflect.New(goValueType).Elem().Interface()

	goValFromJs, err := toGoValue(ctx, jsValue, valueSample)
	if err == nil {
		v, err = reflectAs(goValFromJs, goValueType)
	}

	if err != nil {
		return k, v, newJsToGoErr(jsValue, err, "map value")
	}

	return k, v, nil
}

func JsObjectOrMapToGoMap[T any](input *Value, samples ...T) (v T, err error) {
	return jsObjectOrMapToGoMap(NewTracker[uint64](), input, samples...)
}

func jsObjectOrMapToGoMap[T any](
	tracker *Tracker[uint64],
	input *Value,
	samples ...T,
) (v T, err error) {
	if !input.IsObject() {
		return v, newInvalidJsInputErr("object", input)
	}

	temp, obj, sample, targetType := createGoObjectTarget(input, samples...)

	defer func() {
		v, err = processTempValue("JsObjectOrMapToGoMap", temp, err, sample)
	}()

	var ct CircularTracker[uint64]
	defer ct.cleanup()

	if err := ct.trackValue(tracker, input); err != nil {
		return v, err
	}

	resultMap := reflect.MakeMap(targetType)

	err = eachEntry(obj, func(key, value *Value) error {
		targetKey, targetValue, err := mapEntryToGoWithContext(
			tracker,
			key, value,
			targetType.Key(), targetType.Elem(),
		)
		if err != nil {
			return err
		}

		resultMap.SetMapIndex(targetKey, targetValue)

		return nil
	})
	if err != nil {
		return v, err
	}

	temp = resultMap.Interface()

	return v, err
}

func JsObjectOrMapToGoStruct[T any](
	input *Value,
	samples ...T,
) (v T, err error) {
	return jsObjectOrMapToGoStruct(NewTracker[uint64](), input, samples...)
}

func jsObjectOrMapToGoStruct[T any](
	tracker *Tracker[uint64],
	input *Value,
	samples ...T,
) (v T, err error) {
	if !input.IsObject() {
		return v, newInvalidJsInputErr("object", input)
	}

	temp, obj, sample, targetType := createGoObjectTarget(input, samples...)

	defer func() {
		v, err = processTempValue("JsObjectOrMapToGoStruct", temp, err, sample)
	}()

	var ct CircularTracker[uint64]
	defer ct.cleanup()

	if err := ct.trackValue(tracker, input); err != nil {
		return v, err
	}

	structValue, isStructPtr := setupStructValue(targetType, &temp)
	fieldMap := getFieldMap(structValue.Type())

	if err := processObjectFields(tracker, obj, structValue, fieldMap); err != nil {
		return v, err
	}

	if !isStructPtr {
		temp = structValue.Interface()
	}

	return v, err
}

// setupStructValue initializes the struct value for processing.
func setupStructValue(targetType reflect.Type, temp *any) (reflect.Value, bool) {
	isStructPtr := targetType.Kind() == reflect.Pointer
	if isStructPtr {
		*temp = reflect.New(targetType.Elem()).Interface()

		return reflect.ValueOf(*temp).Elem(), true
	}

	*temp = reflect.New(targetType).Interface()

	return reflect.ValueOf(*temp).Elem(), false
}

// processObjectFields processes each field in the JavaScript object.
func processObjectFields(
	tracker *Tracker[uint64],
	obj ObjectOrMap,
	structValue reflect.Value,
	fieldMap map[string]FieldPath,
) error {
	return eachEntry(obj, func(key, value *Value) error {
		if value.IsNull() || value.IsUndefined() {
			return nil
		}

		fieldInfo, ok := fieldMap[key.String()]
		if !ok {
			return nil
		}

		fieldValue := getFieldValue(structValue, fieldInfo.indices)
		if !fieldValue.IsValid() || !fieldValue.CanSet() {
			return nil
		}

		return setFieldValue(tracker, fieldValue, value, fieldInfo)
	})
}

// getFieldValue navigates to the target field through embedded structs.
func getFieldValue(structValue reflect.Value, indices []int) reflect.Value {
	fieldValue := structValue
	for i, idx := range indices {
		if fieldValue.Kind() == reflect.Pointer {
			if fieldValue.IsNil() {
				if !fieldValue.CanSet() {
					return reflect.Value{}
				}

				fieldValue.Set(reflect.New(fieldValue.Type().Elem()))
			}

			fieldValue = fieldValue.Elem()
		}

		fieldValue = fieldValue.Field(idx)
		if i < len(indices)-1 && !fieldValue.CanSet() {
			return reflect.Value{}
		}
	}

	return fieldValue
}

// setFieldValue sets the value of a struct field, handling JSON unmarshaling.
func setFieldValue(tracker *Tracker[uint64], fieldValue reflect.Value, jsValue *Value, fieldInfo FieldPath) error {
	fieldType := fieldInfo.field.Type

	// An object that was created from this type has the structure of the type, not of
	// its JSON.
	original, hint, ok := jsValue.originalGoValue()
	if ok && reflect.TypeOf(original).AssignableTo(fieldType) {
		fieldValue.Set(reflect.ValueOf(original))

		return nil
	}

	if hint != fieldType && fieldType.Kind() != reflect.Interface && IsImplementsJSONUnmarshaler(fieldType) {
		return setFieldWithJSONUnmarshaler(fieldValue, jsValue, fieldInfo, fieldType)
	}

	return setFieldWithDirectConversion(tracker, fieldValue, jsValue, fieldInfo, fieldType)
}

// setFieldWithJSONUnmarshaler handles fields that implement json.Unmarshaler.
func setFieldWithJSONUnmarshaler(
	fieldValue reflect.Value,
	jsValue *Value,
	fieldInfo FieldPath,
	fieldType reflect.Type,
) error {
	jsonStr, err := jsValue.JSONStringify()
	if err != nil {
		return newJsStringifyErr("object/map field "+fieldInfo.field.Name, err)
	}

	if err := unmarshalField(fieldValue, fieldType, jsonStr); err != nil {
		return fmt.Errorf("cannot unmarshal json: %w, %s=%s", err, fieldInfo.field.Name, jsonStr)
	}

	return nil
}

// setFieldWithDirectConversion handles direct value conversion.
func setFieldWithDirectConversion(
	tracker *Tracker[uint64],
	fieldValue reflect.Value,
	jsValue *Value,
	fieldInfo FieldPath,
	fieldType reflect.Type,
) error {
	fieldSample := reflect.New(fieldType).Elem().Interface()

	var value reflect.Value

	converted, err := toGoValue(tracker, jsValue, fieldSample)
	if err == nil {
		value, err = reflectAs(converted, fieldType)
	}

	if err != nil {
		return newJsToGoErr(
			jsValue, err,
			fmt.Sprintf("object/map field '%s':", fieldInfo.field.Name),
		)
	}

	fieldValue.Set(value)

	return nil
}

// JsObjectToGo handles conversion of JavaScript objects to Go types.
func JsObjectToGo[T any](input *Value, samples ...T) (v T, err error) {
	return jsObjectToGo(NewTracker[uint64](), input, samples...)
}

func jsObjectToGo[T any](
	tracker *Tracker[uint64],
	input *Value,
	samples ...T,
) (v T, err error) {
	if !input.IsObject() {
		return v, newInvalidJsInputErr("object", input)
	}

	_, sample := createTemp(samples...)

	targetType := reflect.TypeOf(sample)
	if targetType == nil {
		targetType = reflect.TypeFor[map[string]any]()
	}

	if targetType.Kind() == reflect.Map {
		return jsObjectOrMapToGoMap(tracker, input, sample)
	}

	if isGoStruct(targetType) {
		return jsObjectOrMapToGoStruct(tracker, input, sample)
	}

	if input.IsArray() {
		return jsArrayToGoWithContext(tracker, input, sample)
	}

	if targetType.Kind() == reflect.Complex64 || targetType.Kind() == reflect.Complex128 {
		return jsObjectToGoComplex(input, targetType, sample)
	}

	// Fallback for other types
	tempPtr := reflect.New(targetType).Interface()

	jsonString, err := input.JSONStringify()
	if err != nil {
		return v, newJsStringifyErr("object", err)
	}

	if err = json.Unmarshal([]byte(jsonString), tempPtr); err != nil {
		err = fmt.Errorf("can not unmarshal json: %w, input=%s", err, jsonString)

		return processTempValue("JsObjectToGo", nil, err, sample)
	}

	// Dereference the pointer to get the actual value
	temp := reflect.ValueOf(tempPtr).Elem().Interface()

	return processTempValue("JsObjectToGo", temp, err, sample)
}

// jsObjectToGoComplex is the opposite of GoComplexToJs.
func jsObjectToGoComplex[T any](input *Value, targetType reflect.Type, sample T) (v T, err error) {
	var parts [2]float64

	for i, name := range []string{"real", "imag"} {
		value, err := input.getProperty(name)
		if err != nil {
			return v, err
		}

		if !value.IsNumber() {
			value.Free()

			return v, newInvalidJsInputErr("complex number", input)
		}

		parts[i] = value.Float64()
	}

	temp := reflect.ValueOf(complex(parts[0], parts[1])).Convert(targetType).Interface()

	return processTempValue("JsObjectToGo", temp, nil, sample)
}

// JsFuncToGo converts a JavaScript function to a Go function. The Go function can be
// used until the runtime is closed, also after input was freed.
func JsFuncToGo[T any](input *Value, samples ...T) (v T, err error) {
	return jsFuncToGo(input, samples...)
}

func jsFuncToGo[T any](input *Value, samples ...T) (v T, err error) {
	if !input.IsFunction() {
		return v, newInvalidJsInputErr("function", input)
	}

	temp, sample := createTemp(samples...)

	defer func() {
		v, err = processTempValue("JsFuncToGo", temp, err, sample)
	}()

	fnType, err := CreateGoBindFuncType(sample)
	if err != nil {
		return v, err
	}

	ctx := input.Context()
	jsFunc := input.keep()
	goFunc := func(args []reflect.Value) (results []reflect.Value) {
		return createJsFunctionHandler(ctx, jsFunc, fnType, args)
	}

	fn := reflect.MakeFunc(fnType, goFunc)
	temp = fn.Interface()

	return v, err
}

// createJsFunctionHandler handles the execution of JavaScript functions from Go.
func createJsFunctionHandler(
	ctx *Context,
	input *Value,
	fnType reflect.Type,
	args []reflect.Value,
) (results []reflect.Value) {
	results = make([]reflect.Value, fnType.NumOut())
	for i := range fnType.NumOut() {
		results[i] = reflect.Zero(fnType.Out(i))
	}

	jsArgs, err := convertArgsToJS(ctx, fnType, args, results)

	defer func() {
		for _, arg := range jsArgs {
			arg.Free()
		}
	}()

	if err != nil {
		return results
	}

	jsResult, err := ctx.Invoke(input, ctx.Global(), jsArgs...)
	if err != nil {
		results[len(results)-1] = reflect.ValueOf(
			fmt.Errorf("JS function execution failed: %w", err),
		)

		return results
	}

	defer jsResult.Free()

	return handleJsFunctionResult(jsResult, fnType, results)
}

// convertArgsToJS converts Go function arguments to JavaScript values. The caller must free the
// values, also those before an argument that can not be converted.
func convertArgsToJS(
	ctx *Context,
	fnType reflect.Type,
	args []reflect.Value,
	results []reflect.Value,
) ([]*Value, error) {
	isVariadic := fnType.IsVariadic()

	numFixedArgs := fnType.NumIn()
	if isVariadic {
		numFixedArgs--
	}

	expectedArgsCount := len(args)
	if isVariadic && len(args) == numFixedArgs+1 &&
		args[numFixedArgs].Kind() == reflect.Slice {
		expectedArgsCount = numFixedArgs + args[numFixedArgs].Len()
	}

	jsArgs := make([]*Value, 0, expectedArgsCount)

	convertArg := func(arg reflect.Value, argIndex int) error {
		jsArg, convErr := reflectedToJs(ctx, arg)
		if convErr != nil {
			argValue := arg.Interface()
			results[len(results)-1] = reflect.ValueOf(
				fmt.Errorf(
					"failed to convert go function argument at index %d '%T=%v' to JS: %w",
					argIndex, argValue, argValue, convErr,
				),
			)

			return convErr
		}

		jsArgs = append(jsArgs, jsArg)

		return nil
	}

	if isVariadic && len(args) == numFixedArgs+1 &&
		args[numFixedArgs].Kind() == reflect.Slice {
		variadicSlice := args[numFixedArgs]

		// Convert fixed arguments
		for i := range numFixedArgs {
			if err := convertArg(args[i], i); err != nil {
				return jsArgs, err
			}
		}

		// Convert variadic arguments
		for i := range variadicSlice.Len() {
			elem := variadicSlice.Index(i)
			if err := convertArg(elem, numFixedArgs+i); err != nil {
				return jsArgs, err
			}
		}
	} else {
		// Convert all arguments directly
		for i, arg := range args {
			if err := convertArg(arg, i); err != nil {
				return jsArgs, err
			}
		}
	}

	return jsArgs, nil
}

// handleJsFunctionResult processes the result of a JavaScript function call.
func handleJsFunctionResult(
	jsResult *Value,
	fnType reflect.Type,
	results []reflect.Value,
) []reflect.Value {
	numOut := fnType.NumOut()

	if jsResult.IsUndefined() || jsResult.IsNull() {
		results[0] = reflect.Zero(fnType.Out(0))
		if numOut == 2 {
			results[1] = reflect.Zero(fnType.Out(1))
		}

		return results
	}

	if goResult, ok := simpleResult(jsResult, fnType.Out(0)); ok {
		results[0] = reflect.ValueOf(goResult)

		return results
	}

	goResult, err := ToGoValue[any](jsResult)
	if err != nil {
		results[len(results)-1] = reflect.ValueOf(
			fmt.Errorf("failed to convert JS function result '%s' to Go: %w", jsResult.Type(), err),
		)

		return results
	}

	// Validate that the conversion is possible before attempting it
	goResultValue := reflect.ValueOf(goResult)

	targetType := fnType.Out(0)
	if !goResultValue.CanConvert(targetType) {
		results[len(results)-1] = reflect.ValueOf(
			fmt.Errorf("failed to convert JS function return value from %T (%v) to %s", goResult, goResult, targetType),
		)

		return results
	}

	results[0] = goResultValue.Convert(targetType)
	if numOut == 2 {
		results[1] = reflect.Zero(fnType.Out(1))
	}

	return results
}

// simpleResult converts a value that needs no tracker. It returns false for all others, and when the
// runtime has failed.
func simpleResult(v *Value, target reflect.Type) (value any, ok bool) {
	var err error

	defer func() { ok = ok && err == nil }()
	defer recoverFailure(nil, &err)

	return v.simpleGoValue(target)
}

// jsStringToGo handles string to various type conversions.
func jsStringToGo[T any](input *Value, sample T) (any, error) {
	stringVal := input.String()
	targetType := reflect.TypeOf(sample)

	if targetType != nil && targetType.Kind() != reflect.Interface {
		if IsNumericType(targetType) {
			return StringToNumeric(stringVal, targetType)
		}

		if targetType.Kind() == reflect.Bool {
			return stringVal != "", nil
		}

		// Handle string-based custom types
		if targetType.Kind() == reflect.String {
			// Convert string to custom string type using reflection
			stringValue := reflect.ValueOf(stringVal)
			if stringValue.Type().ConvertibleTo(targetType) {
				return stringValue.Convert(targetType).Interface(), nil
			}
		}
	}

	return stringVal, nil
}
