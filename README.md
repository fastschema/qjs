# QJS - JavaScript in Go with QuickJS

<p align="center">
  <a href="https://pkg.go.dev/github.com/fastschema/qjs#section-readme" target="_blank" rel="noopener">
    <img src="https://img.shields.io/badge/go.dev-reference-blue?logo=go&logoColor=white" alt="Go.Dev reference" />
  </a>
  <a href="https://goreportcard.com/report/github.com/fastschema/qjs" target="_blank" rel="noopener">
    <img src="https://goreportcard.com/badge/github.com/fastschema/qjs" alt="go report card" />
  </a>
  <a href="https://codecov.io/gh/fastschema/qjs/branch/master" >
    <img src="https://codecov.io/gh/fastschema/qjs/branch/master/graph/badge.svg?token=yluqOtL5z0"/>
  </a>
  <a href="https://github.com/fastschema/qjs/actions" target="_blank" rel="noopener">
    <img src="https://github.com/fastschema/qjs/actions/workflows/ci.yml/badge.svg" alt="test status" />
  </a>
  <a href="https://opensource.org/licenses/MIT" target="_blank" rel="noopener">
    <img src="https://img.shields.io/badge/license-MIT-brightgreen.svg" alt="MIT license" />
  </a>
</p>
<p align="center">
	<a href="https://app.fossa.com/projects/git%2Bgithub.com%2Ffastschema%2Fqjs?ref=badge_shield&issueType=license" alt="FOSSA Status">
		<img src="https://app.fossa.com/api/projects/git%2Bgithub.com%2Ffastschema%2Fqjs.svg?type=shield&issueType=license"/>
	</a>
	<a href="https://app.fossa.com/projects/git%2Bgithub.com%2Ffastschema%2Fqjs?ref=badge_shield&issueType=security" alt="FOSSA Status">
		<img src="https://app.fossa.com/api/projects/git%2Bgithub.com%2Ffastschema%2Fqjs.svg?type=shield&issueType=security"/>
	</a>
</p>

QJS is a CGO-Free, modern JavaScript runtime for Go applications, built on the powerful QuickJS engine. QuickJS is compiled ahead of time to machine code, which is part of the Go package.

QJS allows you to run JavaScript code that you trust efficiently, with full support for ES2023 features, async/await, and Go-JS interoperability.

## Features

- **JavaScript ES6+ Support**: Full ES2023 compatibility via QuickJS.
- **Machine Code Included**: Fast execution without a compile step at the start, see [Platforms](#platforms).
- **Just-in-Time Compiler**: Functions and loops that run often become machine code, see [Just-in-time compiler](#just-in-time-compiler).
- **Go-JS Interoperability**: Seamless data conversion between Go and JavaScript.
- **ProxyValue Support**: Zero-copy sharing of Go values with JavaScript via lightweight proxies.
- **Function Binding**: Expose Go functions to JavaScript and vice versa.
- **Async/Await**: Full support for asynchronous JavaScript execution.
- **Limits**: Configurable limits for memory, stack and execution time.
- **No CGO Dependencies**: No C compiler or shared library is needed.

## Benchmarks

JavaScript engines for Go, measured in January 2027 with the same program. Engines that need cgo are at the end, and the best results without cgo are bold:

| Engine | cgo | JIT | V8 benchmark suite 7 (higher is better) | Process 2 KB of JSON | Call a Go function | Clean runtime with a loaded library | Go version |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **QJS** | no | yes | **30,800** | **15 µs** | 0.2 µs | 90 µs | **1.22** |
| **QJS** | no | no | 4,000 | 20 µs | 0.2 µs | **75 µs** | **1.22** |
| [go-quickjs](https://github.com/go-quickjs/go-quickjs) v0.50.1 | no | yes | 17,800 | 24 µs | 0.17 µs | 1,100 µs | 1.25 |
| [go-quickjs](https://github.com/go-quickjs/go-quickjs) v0.50.1 | no | no | 4,600 | 23 µs | 0.15 µs | 790 µs | 1.25 |
| [ekuma](https://github.com/hajimehoshi/ekuma) v0.6.1 | no | no | 5,200 | 44 µs | 0.06 µs | 1,300 µs | 1.27 |
| [beastjs](https://github.com/liustack/beastjs) v0.36.6 | no | no | 3,600 | 30 µs | 0.17 µs | 2,500 µs | 1.26 |
| [moejs](https://github.com/MoeForge/moejs) v0.1.1 | no | no | 3,100 | 30 µs | **0.04 µs** | 290 µs | 1.25 |
| [modernc.org/quickjs](https://pkg.go.dev/modernc.org/quickjs) v0.28.0 | no | no | 1,100 | 135 µs | 0.25 µs | 6,400 µs | 1.26 |
| [goja](https://github.com/dop251/goja) | no | no | 600 | 120 µs | 0.1 µs | 670 µs | 1.26 |
| [sobek](https://github.com/grafana/sobek) | no | no | 420 | 155 µs | 0.1 µs | 880 µs | 1.26 |
| [v8go](https://github.com/tommie/v8go) v0.46.0 | yes | yes | 71,000 | 23 µs | 1.2 µs | 5,700 µs | 1.19 |
| [v8go](https://github.com/tommie/v8go) v0.46.0 | yes | no | 4,700 | 25 µs | 0.75 µs | 5,600 µs | 1.19 |
| [quickjs-go](https://github.com/buke/quickjs-go) v0.7.8 | yes | no | 1,700 | 120 µs | 7.4 µs | 1,200 µs | 1.21 |

- *Clean runtime with a loaded library* is the time to create a runtime, to run a library of 400 functions and classes, and to call one small function. QJS copies the memory of an earlier runtime when it has run the same code often enough, and the result does not depend on the time or on random numbers. The other engines run the library each time.
- The results are medians of three or four runs, rounded. Single runs can differ by 20% or more, so small differences say nothing.
- Engines with a just-in-time compiler (JIT) have two lines. QJS and v8go use it by default, and were also measured with `DisableJIT` and `--jitless`. The JIT of go-quickjs is experimental, and needs the build tag `quickjs_jit` and the option `WithJIT()`.
- QJS has no JIT on ARM with 32 bits. Compare its line without JIT with the other engines there.

QJS is the fastest engine without cgo in this table for calculations, JSON and clean runtimes. Without its JIT, ekuma and go-quickjs are faster for calculations. Scripts that mostly call small Go functions are faster with moejs, ekuma, goja or sobek. V8 is more than twice as fast for long calculations, but it needs cgo, and calls between Go and JavaScript and new runtimes take longer.

*Benchmarks run on AMD Ryzen 7 7840HS, Go 1.27.5, Linux (container)*

## Example Usage

### Basic Execution

```go
rt, err := qjs.New()
if err != nil {
	log.Fatal(err)
}

defer rt.Close()
ctx := rt.Context()

result, err := ctx.Eval("test.js", qjs.Code(`
	const person = {
		name: "Alice",
		age: 30,
		city: "New York"
	};

	const info = Object.keys(person).map(key =>
		key + ": " + person[key]
	).join(", ");

	// The last expression is the return value
	({ person: person, info: info });
`))
if err != nil {
	log.Fatal("Eval error:", err)
}
defer result.Free()
// Output: name: Alice, age: 30, city: New York
info := result.GetPropertyStr("info")
defer info.Free()
log.Println(info.String())

person := result.GetPropertyStr("person")
defer person.Free()
name := person.GetPropertyStr("name")
defer name.Free()
// Output: Alice
log.Println(name.String())
// Output: 30. Numbers, booleans, null and undefined need no Free.
log.Println(person.GetPropertyStr("age").Int32())
```

### Go function binding

```go
ctx.SetFunc("goFunction", func(this *qjs.This) (*qjs.Value, error) {
    return this.Context().NewString("Hello from Go!"), nil
})

result, err := ctx.Eval("test.js", qjs.Code(`
	const message = goFunction();
	message;
`))
if err != nil {
	log.Fatal("Eval error:", err)
}
defer result.Free()

// Output: Hello from Go!
log.Println(result.String())
```

### HTTP Handlers in JavaScript
```go
package main

import (
	"fmt"
	"log"
	"net/http"

	"github.com/fastschema/qjs"
)

func must[T any](val T, err error) T {
	if err != nil {
		log.Fatalf("Error: %v", err)
	}
	return val
}

const script = `
// JS handlers for HTTP routes
const about = () => {
	return "QuickJS in Go - Hello World!";
};

const contact = () => {
	return "Contact us at contact@example.com";
};

export default { about, contact };
`

func main() {
	rt := must(qjs.New())
	defer rt.Close()
	ctx := rt.Context()

	// Precompile the script to bytecode
	byteCode := must(ctx.Compile("script.js", qjs.Code(script), qjs.TypeModule()))
	// Use a pool of runtimes for concurrent requests
	pool := qjs.NewPool(3, qjs.Option{}, func(r *qjs.Runtime) error {
		results := must(r.Context().Eval("script.js", qjs.Bytecode(byteCode), qjs.TypeModule()))
		// Store the exported functions in the global object for easy access
		r.Context().Global().SetPropertyStr("handlers", results)
		return nil
	})

	// Register HTTP handlers based on JS functions
	val := must(ctx.Eval("script.js", qjs.Bytecode(byteCode), qjs.TypeModule()))
	methodNames := must(val.GetOwnPropertyNames())
	val.Free()
	for _, methodName := range methodNames {
		http.HandleFunc("/"+methodName, func(w http.ResponseWriter, r *http.Request) {
			runtime := must(pool.Get())
			defer pool.Put(runtime)

			// Call the corresponding JS function
			handlers := runtime.Context().Global().GetPropertyStr("handlers")
			defer handlers.Free()
			result := must(handlers.InvokeJS(methodName))
			fmt.Fprint(w, result.String())
			result.Free()
		})
	}

	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprintf(w, "Hello from Go's HTTP server!")
	})

	log.Println("Server listening on :8080")
	if err := http.ListenAndServe(":8080", nil); err != nil {
		log.Fatalf("Server error: %v\n", err)
	}
}
```

### Async operations

**Awaiting a promise**

```go
ctx.SetAsyncFunc("asyncFunction", func(this *qjs.This) {
	go func() {
		time.Sleep(100 * time.Millisecond)
		result := this.Context().NewString("Async result from Go!")
		defer result.Free()

		if err := this.Promise().Resolve(result); err != nil {
			// The runtime was closed in the meantime.
			log.Println(err)
		}
	}()
})

result, err := ctx.Eval("test.js", qjs.Code(`
async function main() {
	const result = await asyncFunction();
	return result;
}
({ main: main() });
`))

if err != nil {
	log.Fatal("Eval error:", err)
}
defer result.Free()

mainFunc := result.GetPropertyStr("main")

// Wait for the promise to resolve
val, err := mainFunc.Await()
if err != nil {
	log.Fatal("Await error:", err)
}

// Output: Async result from Go!
log.Println("Awaited value:", val.String())
val.Free()
```

A goroutine can use the runtime while a script runs: its calls start when the script waits, calls a Go function or ends. Do not wait in a Go function for a goroutine that can only go on after this function has returned. To run scripts in parallel, use a [pool](#pool) of runtimes.

**Top level await**

```go
// asyncFunction is already defined above
result, err := ctx.Eval("test.js", qjs.Code(`
	async function main() {
		const result = await asyncFunction();
		return result;
	}
	await main()
`), qjs.FlagAsync())

if err != nil {
	log.Fatal("Eval error:", err)
}

defer result.Free()
log.Println(result.String())
```

### Call JS function from Go

```go
// Call JS function from Go
result, err := ctx.Eval("test.js", qjs.Code(`
	function add(a, b) {
		return a + b;
	}

	function errorFunc() {
		throw new Error("test error");
	}

	({
		addFunc: add,
		errorFunc: errorFunc
	});
`))

if err != nil {
	log.Fatal("Eval error:", err)
}
defer result.Free()

jsAddFunc := result.GetPropertyStr("addFunc")
defer jsAddFunc.Free()

goAddFunc, err := qjs.JsFuncToGo[func(int, int) (int, error)](jsAddFunc)
if err != nil {
	log.Fatal("Func conversion error:", err)
}

total, err := goAddFunc(1, 2)
if err != nil {
	log.Fatal("Func execution error:", err)
}

// Output: 3
log.Println("Addition result:", total)

jsErrorFunc := result.GetPropertyStr("errorFunc")
defer jsErrorFunc.Free()

goErrorFunc, err := qjs.JsFuncToGo[func() (any, error)](jsErrorFunc)
if err != nil {
	log.Fatal("Func conversion error:", err)
}

_, err = goErrorFunc()
if err != nil {
	// Output:
	// JS function execution failed: Error: test error
  //  at errorFunc (test.js:7:13)
	log.Println(err.Error())
}
```

### ES Modules

```go
// Load a utility module
if _, err = ctx.Load("math-utils.js", qjs.Code(`
	export function add(a, b) {
		return a + b;
	}

	export function multiply(a, b) {
		return a * b;
	}

	export function power(base, exponent) {
		return Math.pow(base, exponent);
	}

	export const PI = 3.14159;
	export const E = 2.71828;
	export default {
		add,
		multiply,
		power,
		PI,
		E
	};
`)); err != nil {
	log.Fatal("Module load error:", err)
}

// Use the module
result, err := ctx.Eval("use-math.js", qjs.Code(`
	import mathUtils, { add, multiply, power, PI } from 'math-utils.js';

	const calculations = {
		addition: add(10, 20),
		multiplication: multiply(6, 7),
		power: power(2, 8),
		circleArea: PI * power(5, 2),
		defaultAdd: mathUtils.add(10, 20)
	};

	export default calculations;
`), qjs.TypeModule())

if err != nil {
	log.Fatal("Module eval error:", err)
}

// Output:
// Addition: 30
// Multiplication: 42
// Power: 256
// Circle Area: 78.54
// Default Add: 30
fmt.Printf("Addition: %d\n", result.GetPropertyStr("addition").Int32())
fmt.Printf("Multiplication: %.0f\n", result.GetPropertyStr("multiplication").Float64())
fmt.Printf("Power: %.0f\n", result.GetPropertyStr("power").Float64())
fmt.Printf("Circle Area: %.2f\n", result.GetPropertyStr("circleArea").Float64())
fmt.Printf("Default Add: %.d\n", result.GetPropertyStr("defaultAdd").Int32())
result.Free()
```

**Named exports**

`Eval` returns the default export of a module. Use `FlagExports` to get an object with all exports:

```go
exports, err := ctx.Eval("greet.js", qjs.Code(`
	export function greet(name) { return "Hello, " + name; }
	export const version = 2;
`), qjs.FlagExports())
if err != nil {
	log.Fatal(err)
}
defer exports.Free()

greeting, err := exports.Invoke("greet", "Alice") // Hello, Alice
```

**Modules that are not files**

Set `ModuleLoader` to return the source code of the modules that scripts import, for example from a database. Return `fs.ErrNotExist` for an unknown module, which is then loaded from `CWD` or `FS`, if one of them is set.

```go
modules := map[string]string{
	"main.js":     `import { add } from './lib/math.js'; export default add(1, 2)`,
	"lib/math.js": `export const add = (a, b) => a + b`,
}

rt, err := qjs.New(qjs.Option{
	ModuleLoader: func(name string) (string, error) {
		if code, ok := modules[name]; ok {
			return code, nil
		}
		return "", fs.ErrNotExist
	},
})
// ...
result, err := rt.Eval("main.js", qjs.TypeModule()) // 3
```

### Bytecode Compilation

```go
script := `
	function fibonacci(n) {
		if (n <= 1) return n;
		return fibonacci(n - 1) + fibonacci(n - 2);
	}

	function factorial(n) {
		return n <= 1 ? 1 : n * factorial(n - 1);
	}

	const result = {
		fib10: fibonacci(10),
		fact5: factorial(5),
		timestamp: Date.now()
	};

	result;
`

// Compile the script to bytecode
bytecode, err := ctx.Compile("math-functions.js", qjs.Code(script))
if err != nil {
	log.Fatal("Compilation error:", err)
}

fmt.Printf("Bytecode size: %d bytes\n", len(bytecode))

// Execute the compiled bytecode
result, err := ctx.Eval("compiled-math.js", qjs.Bytecode(bytecode))
if err != nil {
	log.Fatal("Bytecode execution error:", err)
}

fmt.Printf("Fibonacci(10): %d\n", result.GetPropertyStr("fib10").Int32())
fmt.Printf("Factorial(5): %d\n", result.GetPropertyStr("fact5").Int32())
result.Free()
```

All runtimes of a process share bytecode, and also source code that runs more than once with the same file name. The first runtime does the work, and the others only load the functions that scripts call. QJS keeps up to 64 MiB of such code in memory.

### ProxyValue Support

ProxyValue is a feature that allows you to pass Go values directly to JavaScript without full serialization, enabling efficient sharing of complex objects, functions, and resources.

ProxyValue creates a lightweight JavaScript wrapper around Go values, storing only a reference ID rather than copying the entire value. This is particularly useful for **pass-through scenarios** where JavaScript receives a Go value and passes it back to Go without needing to access its contents.

Key benefits:
- **Zero-copy data sharing** - no serialization/deserialization overhead.
- **Pass-through efficiency** - JavaScript can hold and return Go values without conversion.
- **Type preservation** - original Go types are maintained across boundaries.
- **Resource efficiency** - perfect for objects like `context.Context`, database connections, or large structs.

#### Basic ProxyValue Usage

```go
// Create a Go function that accepts context and a number
goFuncWithContext := func(c context.Context, num int) int {
	// Access context values in Go
	log.Println("Context value:", c.Value("key"))
	return num * 2
}

// Convert Go function to JavaScript function
jsFuncWithContext, err := qjs.ToJsValue(ctx, goFuncWithContext)
if err != nil {
	log.Fatal("Func conversion error:", err)
}
// The global object owns the function now, so it must not be freed.
ctx.Global().SetPropertyStr("funcWithContext", jsFuncWithContext)

// Create a helper function that returns a ProxyValue
ctx.SetFunc("$context", func(this *qjs.This) (*qjs.Value, error) {
	// Create context as ProxyValue - JavaScript will never access its contents
	passContext := context.WithValue(context.Background(), "key", "value123")
	val := ctx.NewProxyValue(passContext)
	return val, nil
})

// JavaScript gets context as ProxyValue and passes it to Go function
result, err := ctx.Eval("test.js", qjs.Code(`
	funcWithContext($context(), 10);
`))
if err != nil {
	log.Fatal("Eval error:", err)
}
defer result.Free()

// Output: 20
log.Println("Result:", result.Int32())
```

### GO-JS Conversion

```go
package main

import (
	"fmt"
	"log"

	"github.com/fastschema/qjs"
)

type Post struct {
	ID     int    `json:"id"`
	Name   string `json:"name"`
	Author User   `json:"author"`
}

type User struct {
	ID   int    `json:"id"`
	Name string `json:"name"`
	Age  int    `json:"age"`
}

// Method on User struct
func (u User) GetDisplayName() string {
	return fmt.Sprintf("%s (%d)", u.Name, u.Age)
}

func (u User) IsAdult() bool {
	return u.Age >= 18
}

func main() {
	rt, err := qjs.New()
	if err != nil {
		log.Fatalf("Failed to create QuickJS runtime: %v", err)
	}
	defer rt.Close()
	ctx := rt.Context()

	ctx.Global().SetPropertyStr("goInt", ctx.NewInt32(55))
	ctx.Global().SetPropertyStr("goString", ctx.NewString("Hello, World!"))
	jsUser, err := qjs.ToJsValue(ctx, User{ID: 1, Name: "Alice", Age: 25})
	if err != nil {
		log.Fatalf("Failed to convert User to JS value: %v", err)
	}
	ctx.Global().SetPropertyStr("goUser", jsUser)

	result, err := ctx.Eval("test.js", qjs.Code(`
		const post = {
			id: goInt,
			name: goString,
			author: goUser,
			displayName: goUser.GetDisplayName(),
			isAdult: goUser.IsAdult()
		};
		post;
	`))
	if err != nil {
		log.Fatalf("Failed to evaluate JS code: %v", err)
	}
	defer result.Free()

	goPost, err := qjs.ToGoValue[Post](result)
	if err != nil {
		log.Fatalf("Failed to convert JS value to Post: %v", err)
	}

	// Output:
	// Post ID: 55
	// Post Name: Hello, World!
	// Author ID: 1
	// Author Name: Alice
	// Author Age: 25
	// Author Display Name: Alice (25)
	// Author Is Adult: true
	log.Printf("Post ID: %d\n", goPost.ID)
	log.Printf("Post Name: %s\n", goPost.Name)
	log.Printf("Author ID: %d\n", goPost.Author.ID)
	log.Printf("Author Name: %s\n", goPost.Author.Name)
	log.Printf("Author Age: %d\n", goPost.Author.Age)
	log.Printf("Author Display Name: %s\n", goPost.Author.GetDisplayName())
	log.Printf("Author Is Adult: %t\n", goPost.Author.IsAdult())
}
```

**Values that a script changes**

`ToJsValue` copies the data of a Go value. When a script returns the object, `ToGoValue` converts its current content, with the changes of the script:

| Go value | What Go receives |
|----------|------------------|
| Maps, slices, arrays and structs without exported methods | The current content, in the original Go type. If it does not fit into this type any more, the type is the one of a JavaScript object, such as `map[string]any` |
| Structs with exported methods, `error`, channels and functions | The original value. **Changes of the script are lost** |
| `ProxyValue` | The original value |

- To receive the changes of a struct with methods, return a copy, for example `({...user})`, and convert it with `qjs.ToGoValue[User](result)`.
- Unexported fields, and fields with the tag `json:"-"`, are not visible to scripts. They are empty in a struct that was converted back.
- Dates have a precision of milliseconds and are converted to UTC. Integers above 2<sup>53</sup> lose precision.
- An invalid `Date` and a value with more than 10000 nested levels can not be converted, and `ToGoValue` returns an error.

**Errors**

When a Go function returns an error, the script receives an `Error` with the same message. If the script does not catch it, or throws it again, `errors.Is` and `errors.As` find the original error in the error that `Eval` or `Invoke` returns:

```go
ctx.SetFunc("load", func(this *qjs.This) (*qjs.Value, error) {
	return nil, sql.ErrNoRows
})

_, err := ctx.Eval("a.js", qjs.Code(`load()`))
errors.Is(err, sql.ErrNoRows) // true
```

### Pool

```go
package main

import (
	"log"
	"sync"

	"github.com/fastschema/qjs"
)

func main() {
	setupFunc := func(rt *qjs.Runtime) error {
		ctx := rt.Context()
		ctx.Eval("setup.js", qjs.Code(`
			function getMessage(workerId, taskId) {
				return "Hello from pooled runtime: " + workerId + "-" + taskId;
			}
		`))
		return nil
	}
	// Create a pool with 3 runtimes
	pool := qjs.NewPool(3, qjs.Option{}, setupFunc)
	numWorkers := 5
	numTasks := 3
	var wg sync.WaitGroup

	for i := range numWorkers {
		wg.Add(1)
		go func(workerID int) {
			defer wg.Done()
			for j := 0; j < numTasks; j++ {
				rt, err := pool.Get()
				if err != nil {
					log.Fatalf("Failed to get runtime from pool: %v", err)
				}
				defer pool.Put(rt)
				ctx := rt.Context()
				workerIdValue := ctx.NewInt32(int32(workerID))
				taskIdValue := ctx.NewInt32(int32(j))
				ctx.Global().SetPropertyStr("workerID", workerIdValue)
				ctx.Global().SetPropertyStr("taskID", taskIdValue)

				// Use the runtime
				result, err := ctx.Eval("pool-test.js", qjs.Code(`
					({
						message: getMessage(workerID, taskID),
						timestamp: Date.now(),
					});
				`))
				if err != nil {
					log.Fatalf("JS execution error: %v", err)
				}
				defer result.Free()
				log.Println(result.GetPropertyStr("message").String())
			}
		}(i)
	}
	wg.Wait()
}
```

## Installation

```bash
go get github.com/fastschema/qjs
```


```go
import "github.com/fastschema/qjs"
```

**Compatible with Go 1.22.0+**

## Architecture

```
csrc/*.c (with QuickJS) ── Zig (Clang, LLD) ──> qjs_amd64.bin, qjs_arm64.bin, qjs_arm.bin
```

QuickJS is compiled to machine code, which is part of the Go package. At run time, QJS loads it into memory once and calls it on a stack of its own. Each runtime has its own region of address space with its stack and its memory. QuickJS does not use the C library or the operating system directly: when it needs a file, the time or more memory, it asks Go.

### Platforms

QJS runs on Linux, macOS and Windows, on arm64 and on amd64 processors with SSE4.2 (since about 2009). On Linux, it also runs on ARM processors with 32 bits since ARMv7 (`GOARCH=arm GOARM=7`), which was only tested in an emulator so far. Programs for other platforms can be compiled, but `qjs.New` returns `ErrUnsupportedPlatform`.

A runtime reserves 4 GiB of address space, but only uses the memory that it needs: about 5 MiB for the stack (6 MiB on arm64) and 1 MiB for the start.

On ARM with 32 bits, all runtimes of a process share an address space of 2 to 4 GiB with the rest of the program. A runtime reserves 64 MiB of it, so a script can use about 57 MiB, or what `MemoryLimit` needs, at most 512 MiB. About 50 runtimes fit with 64 MiB each, and about 100 with a `MemoryLimit` of 16 MiB. `qjs.New` returns an error when no address space is left.

### Just-in-time compiler

On amd64 and arm64, functions and loops that run often are translated to machine code. Short scripts never start the compiler. Its memory is not part of `MemoryLimit`: it starts with 1 MiB for the code, and needs at most 112 MiB for a runtime. This memory can be written and executed. If the system does not allow that, or if there is no memory left, scripts run without the compiler and have the same results. Set `DisableJIT` to switch it off.

## API Reference

### Core Types

| Type | Description |
|------|-------------|
| `Runtime` | Main JavaScript runtime instance |
| `Context` | JavaScript execution context |
| `Value` | JavaScript value wrapper |
| `Pool` | Runtime pool for performance |
| `ProxyRegistry` | Thread-safe registry for ProxyValue objects |

### Key Methods

```go
// Runtime Management
rt, err := qjs.New(options...)           // Create runtime
rt.Close()                               // Cleanup runtime
ctx.Eval(filename, code, flags...)        // Execute JavaScript
rt.Load(filename, code)                  // Load module
rt.Compile(filename, code)               // Compile to bytecode
...

// Context Operations  
ctx := ctx                      // Get context
ctx.Global()                             // Access global object
ctx.SetFunc(name, fn)                    // Bind Go function
ctx.SetAsyncFunc(name, fn)               // Bind async function
ctx.NewString(s)                         // Create JS string
ctx.NewObject()                          // Create JS object
ctx.NewProxyValue(v)                     // Create ProxyValue from Go value
...

// Value Operations
value.String()                           // Convert to Go string
value.Int32()                            // Convert to Go int32
value.Bool()                             // Convert to Go bool
value.GetPropertyStr(name)               // Get object property
value.SetPropertyStr(name, val)          // Set object property
value.IsQJSProxyValue()                  // Check if value is a ProxyValue
value.Free()                             // Release memory
...

// ProxyValue Operations
qjs.ToGoValue[T](value)               // Extract Go value from ProxyValue
qjs.ToJsValue(ctx, goValue)             // Convert Go value to JS (auto-detects ProxyValue need)
...
```

### Configuration Options

```go
type Option struct {
    CWD                string  // Host directory that scripts see as "/", default: no access to files
    FS                 fs.FS   // Read-only file system, used instead of CWD
    ModuleLoader       func(name string) (string, error) // Returns the source code of a module
    MaxStackSize       int     // Stack size limit in bytes, default and maximum: 1 MiB
    MemoryLimit        int     // Memory usage limit  
    MaxExecutionTime   int     // Time limit in milliseconds for each call into the runtime
    GCThreshold        int     // GC trigger threshold
    DisableJIT         bool    // Runs scripts without the just-in-time compiler (ARM with 32 bits has none)
}
```

## Performance & Security

**Optimization Tips:**
1. Use runtime pools for concurrent applications. If each request needs a clean runtime, create one: `qjs.New` takes less than a millisecond.
2. Use the same file name when you evaluate the same code again, so that runtimes can share it. For large scripts, compile them once and use the bytecode.
3. Use ProxyValue for large objects or shared state to avoid serialization overhead.
4. Minimize small object conversions between Go and JS - prefer ProxyValue for complex types.
5. Set appropriate memory limits.

**Security**

**Only run scripts that you have written or reviewed.** QJS is not a sandbox for code of strangers. QuickJS runs as machine code in the process of your program, so a bug in the engine can crash the process or give a script access to its memory. Run code that you do not trust in another process with the protection of the operating system.

QJS protects against mistakes in scripts:

- **No file access by default.** Set `FS` to give scripts a read-only file system. Set `CWD` to give them a directory, for example `"."` for the working directory. Scripts can read, change and delete the files in it.
- **Set `MemoryLimit` and `MaxExecutionTime`** to stop scripts that need too much. There is no limit by default.
- **No network access and no environment variables** of the process. The system clock is available.

### Memory Management

**Critical Rules:**
- Always call `Free()` on the values that you receive, also on the results of `GetPropertyStr` and `GetPropertyIndex`. Only numbers, booleans, `null` and `undefined` do not need it.
- Always call `rt.Close()` when done with runtime.
- Don't free functions registered to global object.
- Don't free the global object.
- The arguments of a Go function (`this.Args()`) are freed automatically. Call `Free()` on large arguments to release their memory at once.
- Each evaluation of a module keeps about 1 KB until the runtime is closed. Evaluate a module once and call its functions, or use a new runtime from time to time.
- Don't free a value after you pass it to `SetProperty`, `SetPropertyStr` or `SetPropertyIndex` – the object owns it.
- Don't use a promise after `Await()` – it is released, and `Free()` has no effect.
- When `rt.IsUsable()` returns false, for example after its context was canceled, the runtime can only be closed. `Pool.Put` does this for you. The error of the failed call matches `qjs.ErrRuntimeUnusable`.

```go
// Correct pattern
result, err := ctx.Eval("script.js", code)
if err != nil {
  return err
}

// Always free values
defer result.Free()
```

**Choose QJS when you need:**
- Modern JavaScript features.
- No CGO and no dependencies.
- Plugins and scripts that you review before you run them.
- High performance with low memory footprint.

## Building from Source

### Prerequisites

- Go 1.22.0+
- [Zig](https://ziglang.org/) 0.17.1, only if you change the C code
- Make

### Quick Build

**Development Setup:**

```bash
git clone https://github.com/fastschema/qjs.git
cd qjs

# Compile the C code to machine code
make build

# Run tests
go test ./...
```

**Code Standards:**
- Follow standard Go conventions (`gofmt`, `golangci-lint`).
- Add tests for new features.
- Update documentation for API changes.
- Keep commit messages clear and descriptive.

## Contributing

We'd love your help making QJS better! Here's how:

1. **Found a bug?** [Open an issue](https://github.com/fastschema/qjs/issues).
2. **Want a feature?** Start a discussion.
3. **Ready to code?** Fork, branch, test, and submit a PR.
4. **Review PRs** - help review and test contributions.
5. **Star the repo** - it helps us grow!

## Support & Community

- **Documentation**: [GoDoc](https://godoc.org/github.com/fastschema/qjs)
- **Issues**: [GitHub Issues](https://github.com/fastschema/qjs/issues)
- **Discussions**: [GitHub Discussions](https://github.com/fastschema/qjs/discussions)

**Getting Help:**
1. Check existing issues and documentation.
2. Create a minimal reproduction case.
3. Include Go version, OS, and QJS version.
4. Be specific about expected vs actual behavior.

## Roadmap
Planned features and improvements:
- Enhanced ProxyValue capabilities.
- Improved GO-JS type conversions.
- More examples and documentation.
- Performance optimizations.
- Node.js-like standard library.

## License

MIT License - see [LICENSE](LICENSE) file.

## Acknowledgments

Built on the shoulders of giants:

- **[QuickJS](https://bellard.org/quickjs/)** by Fabrice Bellard - The elegant JavaScript engine.
- **[beastjs](https://github.com/liustack/beastjs)** - The register machine that makes QuickJS fast.
- **[QuickJS-NG](https://github.com/quickjs-ng/quickjs)** - Maintained QuickJS fork, the source of the `qjs:std` and `qjs:os` modules.
- **[musl](https://musl.libc.org)** - The mathematical functions.

---

**Ready to run JavaScript in your Go apps?**

```bash
go get github.com/fastschema/qjs
```

**Questions? Ideas? Contributions?** We're here to help → [Start a discussion](https://github.com/fastschema/qjs/discussions)
