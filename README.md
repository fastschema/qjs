# QJS - JavaScript in Go with QuickJS and Wazero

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

QJS is a CGO-Free, modern, secure JavaScript runtime for Go applications, built on the powerful QuickJS engine and Wazero WebAssembly runtime.

QJS allows you to run JavaScript code safely and efficiently, with full support for ES2023 features, async/await, and Go-JS interoperability.

## Features

- **JavaScript ES6+ Support**: Full ES2023 compatibility via QuickJS (NG fork).
- **WebAssembly Execution**: Secure, sandboxed runtime using Wazero.
- **Go-JS Interoperability**: Seamless data conversion between Go and JavaScript.
- **ProxyValue Support**: Zero-copy sharing of Go values with JavaScript via lightweight proxies.
- **Function Binding**: Expose Go functions to JavaScript and vice versa.
- **Async/Await**: Full support for asynchronous JavaScript execution.
- **Memory Safety**: Memory-safe execution environment with configurable limits.
- **No CGO Dependencies**: Pure Go implementation with WebAssembly.

## Benchmarks

JavaScript engines for Go that do not need CGO, measured in December 2026 with the same program:

| Engine | V8 benchmark suite 7 (higher is better) | Process 2 KB of JSON | Call a Go function | Clean runtime with a loaded library | Go version |
| --- | --- | --- | --- | --- | --- |
| **QJS** | 540 | 300 µs | 0.8 µs | **50 µs** | **1.22** |
| [goja](https://github.com/dop251/goja) | 480 | 145 µs | 0.1 µs | 800 µs | 1.26 |
| [sobek](https://github.com/grafana/sobek) | 330 | 190 µs | 0.1 µs | 1,300 µs | 1.26 |
| [modernc.org/quickjs](https://pkg.go.dev/modernc.org/quickjs) v0.28.0 | 850 | 160 µs | 0.3 µs | 6,800 µs | 1.26 |
| [moejs](https://github.com/MoeForge/moejs) v0.1.1 | 2,900 | 35 µs | 0.05 µs | 500 µs | 1.25 |
| [beastjs](https://github.com/liustack/beastjs) v0.36.6 | 3,000 | 40 µs | 0.2 µs | 2,900 µs | 1.26 |
| [go-quickjs](https://github.com/go-quickjs/go-quickjs) v0.50.1 | 3,800 | **30 µs** | 0.2 µs | 1,100 µs | 1.25 |
| [ekuma](https://github.com/hajimehoshi/ekuma) v0.6.1 | **4,200** | 60 µs | 0.07 µs | 1,600 µs | 1.27 |

- *Clean runtime with a loaded library* is the time to get a runtime that no other request has used, with a library of 400 functions and classes, and to call one small function. QJS uses a [snapshot](#snapshots). The other engines run the library each time.
- The results are rounded, and can change by about 15% between two runs.

QJS is a good choice when scripts must not share state between requests, when you want them to run inside the sandbox of a WebAssembly module, or when you need an older Go version. For scripts that mostly calculate, the newest engines are much faster.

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
┌─────────────┐      ┌─────────────┐      ┌─────────────┐
│   Your Go   │      │   Wazero    │      │   QuickJS   │
│ Application │ ---> │ WebAssembly │ ---> │ JavaScript  │
│             │      │  Runtime    │      │   Engine    │
└─────────────┘      └─────────────┘      └─────────────┘
       ^                    ^                     ^
       │                    │                     │
   Structured           Sandboxed              ES2023
      Data              Execution            JavaScript
       │                    │                     │
       └────────────────────┴─────────────────────┘
                           QJS
```

### Snapshots

A snapshot holds the state of a runtime after its scripts have run. Creating a runtime from a snapshot is much faster than creating a new one and running the scripts again. Use it when each request needs a clean runtime:

```go
package main

import (
	"fmt"
	"log"

	"github.com/fastschema/qjs"
)

func main() {
	rt, err := qjs.New()
	if err != nil {
		log.Fatal(err)
	}

	if _, err = rt.Eval("setup.js", qjs.Code(`
		let count = 0;
		function handle(name) { return "Hello " + name + ", request " + ++count; }
	`)); err != nil {
		log.Fatal(err)
	}

	snapshot, err := rt.Snapshot()
	if err != nil {
		log.Fatal(err)
	}
	rt.Close()

	// Put gives a runtime the state of the snapshot again.
	pool := snapshot.NewPool(3)

	for _, name := range []string{"Alice", "Bob"} {
		rt, err := pool.Get()
		if err != nil {
			log.Fatal(err)
		}

		result, err := rt.Eval("request.js", qjs.Code(fmt.Sprintf("handle(%q)", name)))
		if err != nil {
			log.Fatal(err)
		}

		fmt.Println(result.String()) // always "request 1"
		result.Free()
		pool.Put(rt)
	}
}
```

- `snapshot.New()` creates a runtime without a pool. `snapshot.Recycle(rt)` closes a runtime and returns a new one that uses the same memory.
- The runtimes have the options of the original runtime, but their own random numbers and `performance.now()`.
- Go functions are shared by all runtimes of a snapshot. They must be safe for concurrent use, and must use `this.Context()` instead of the context of the original runtime. Set functions that need values of the current request in the setup functions of `snapshot.NewPool`.
- Do not use a runtime or its values after `pool.Put(rt)` or `snapshot.Recycle(rt)`.
- Files that scripts have opened are not part of a snapshot.
- `rt.Snapshot()` returns an error if the runtime was created with `DisableBuildCache` or `ProxyFunction`. Such a runtime has its own compiled QuickJS module, which is released when the runtime is closed, but the runtimes of a snapshot need to share it. Most programs do not set these options.

## API Reference

### Core Types

| Type | Description |
|------|-------------|
| `Runtime` | Main JavaScript runtime instance |
| `Context` | JavaScript execution context |
| `Value` | JavaScript value wrapper |
| `Pool` | Runtime pool for performance |
| `Snapshot` | State of a runtime, to create more runtimes quickly |
| `ProxyRegistry` | Thread-safe registry for ProxyValue objects |

### Key Methods

```go
// Runtime Management
rt, err := qjs.New(options...)           // Create runtime
rt.Close()                               // Cleanup runtime
ctx.Eval(filename, code, flags...)        // Execute JavaScript
rt.Load(filename, code)                  // Load module
rt.Compile(filename, code)               // Compile to bytecode
snapshot, err := rt.Snapshot()           // Save the state of the runtime
rt, err := snapshot.New()                // Create a runtime with this state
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
    ModuleConfig       func(wazero.ModuleConfig) wazero.ModuleConfig // Changes the clock, environment, ...
    MaxStackSize       int     // Stack size limit in bytes, default and maximum: 1 MiB
    MemoryLimit        int     // Memory usage limit  
    MaxExecutionTime   int     // Time limit in milliseconds for each call into the runtime
    GCThreshold        int     // GC trigger threshold
    CacheDir           string  // Compilation cache directory
}
```

## Performance & Security

**Optimization Tips:**
1. Use runtime pools for concurrent applications. If each request needs a clean runtime, use the pool of a [snapshot](#snapshots).
2. Compile frequently-used scripts to bytecode.
3. Use ProxyValue for large objects or shared state to avoid serialization overhead.
4. Minimize small object conversions between Go and JS - prefer ProxyValue for complex types.
5. Set appropriate memory limits.

**Security**

- **No file access by default.** Set `FS` to give scripts a read-only file system. Set `CWD` to give them a directory, for example `"."` for the working directory. Scripts can read, change and delete the files in it.
- **The system clock is available** to scripts. Use `ModuleConfig` to replace it, for example with `config.WithWalltime(...)`. Environment variables are only visible if you add them with `config.WithEnv(...)`.
- **Set `MemoryLimit` and `MaxExecutionTime`** for code that you do not trust. There is no limit by default.
- **No network access** from JavaScript (unless explicitly allowed).
- **Contained memory** - QuickJS runs in WebAssembly and can not access the memory of the Go process.
- **No CGO attack surface**.
- **Deterministic resource cleanup**.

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
- Secure modern JavaScript features.
- Single dependency (Wazero), no CGO.
- Supports plugin systems and user-generated code.
- Compliant with strict security requirements.
- High performance with low memory footprint.

## Building from Source

### Prerequisites

- Go 1.23.0+
- WASI SDK (for WebAssembly compilation)
- CMake 3.16+
- Make

### Quick Build

**Development Setup:**

```bash
# Clone with submodules
git clone --recursive https://github.com/fastschema/qjs.git
cd qjs

# Install WASI SDK (Linux/macOS)
curl -L https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-20/wasi-sdk-20.0-linux.tar.gz | tar xz
sudo mv wasi-sdk-20.0 /opt/wasi-sdk

# Build WebAssembly module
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
- **[Wazero](https://wazero.io/)** - Pure Go WebAssembly runtime.
- **[QuickJS-NG](https://github.com/quickjs-ng/quickjs)** - Maintained QuickJS fork.

---

**Ready to run JavaScript safely in your Go apps?**

```bash
go get github.com/fastschema/qjs
```

**Questions? Ideas? Contributions?** We're here to help → [Start a discussion](https://github.com/fastschema/qjs/discussions)
