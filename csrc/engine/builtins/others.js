// Built-in objects and functions that quickjs-ng has and the engine does not.
(function(kit) {
	"use strict";

	const {call, construct, helperProto, dispose, asyncDispose, toStringTag, Error, TypeError, RangeError,
		ReferenceError, defineProperty} = kit;
	const isObject = v => (typeof v === "object" && v !== null) || typeof v === "function";
	const define = (target, key, value, flags) =>
		defineProperty(target, key, {__proto__: null, writable: true, configurable: true, ...flags, value});
	const append = (list, value) => define(list, list.length, value, {enumerable: true});
	const done = () => ({value: undefined, done: true});

	// ---- iterators ----

	// GetMethod: undefined and null are the same.
	const getMethod = (object, key) => {
		const method = object[key];
		if (method === undefined || method === null) return undefined;
		if (typeof method !== "function") throw new TypeError("not a function");
		return method;
	};

	const close = iterator => {
		const method = getMethod(iterator, "return");
		if (method && !isObject(call(iterator, method))) throw new TypeError("not an object");
	};

	// Closes the iterator before it throws an error.
	const fail = (iterator, error) => {
		try {
			close(iterator);
		} catch {}
		throw error;
	};

	const checkIterator = iterator => {
		if (!isObject(iterator)) throw new TypeError("not an object");
	};

	const checkSize = (iterator, size, name) => {
		if (typeof size !== "number" || size % 1 !== 0) fail(iterator, new TypeError(name + " is not an integral number"));
		if (size < 1 || size > 0xffffffff) fail(iterator, new RangeError(name + " out of range"));
	};

	const step = (iterator, next) => {
		const result = call(iterator, next);
		if (!isObject(result)) throw new TypeError("not an object");
		return result;
	};

	// Yields arrays with size values. Windows overlap, chunks do not.
	const batches = (iterator, size, windows, partial) => {
		const next = iterator.next;
		let state = "suspended";
		let buffer = [];

		return {
			__proto__: helperProto,
			next() {
				if (state === "running") throw new TypeError("iterator is already running");
				if (state === "done") return done();
				state = "running";
				let finished = true;
				try {
					for (;;) {
						const result = step(iterator, next);
						if (result.done) {
							if (buffer.length === 0 || !partial || buffer.length === size) return done();
							return {value: buffer, done: false};
						}
						const value = result.value;
						if (buffer.length === size) {
							const rest = [];
							if (windows) for (let i = 1; i < size; i++) append(rest, buffer[i]);
							buffer = rest;
						}
						append(buffer, value);
						if (buffer.length === size) {
							finished = false;
							return {value: buffer, done: false};
						}
					}
				} finally {
					state = finished ? "done" : "suspended";
				}
			},
			return() {
				if (state === "running") throw new TypeError("iterator is already running");
				if (state === "done") return done();
				state = "done";
				close(iterator);
				return done();
			},
		};
	};

	const iterators = {
		chunks(chunkSize) {
			checkIterator(this);
			checkSize(this, chunkSize, "chunkSize");
			return batches(this, chunkSize, false, true);
		},
		windows(windowSize, undersized = undefined) {
			checkIterator(this);
			checkSize(this, windowSize, "windowSize");
			if (undersized !== undefined && undersized !== "only-full" && undersized !== "allow-partial")
				fail(this, new TypeError("undersized option must be 'allow-partial' or 'only-full'"));
			return batches(this, windowSize, true, undersized === "allow-partial");
		},
		includes(searchElement, skippedElements = undefined) {
			checkIterator(this);
			let skip = 0;
			if (skippedElements !== undefined) {
				skip = skippedElements;
				if (typeof skip !== "number" || skip !== skip || (skip % 1 !== 0 && skip !== Infinity && skip !== -Infinity))
					fail(this, new TypeError("not an integral number"));
				if (skip < 0 || (skip > 9007199254740991 && skip !== Infinity)) fail(this, new RangeError("must be positive"));
			}
			const next = this.next;
			for (let i = 0; ; i++) {
				const result = step(this, next);
				if (result.done) return false;
				const value = result.value;
				if (i >= skip && (value === searchElement || (value !== value && searchElement !== searchElement))) {
					close(this);
					return true;
				}
			}
		},
		join(separator) {
			checkIterator(this);
			let glue = ",";
			if (separator !== undefined) {
				try {
					glue = `${separator}`;
				} catch (error) {
					fail(this, error);
				}
			}
			const next = this.next;
			let text = "";
			for (let first = true; ; first = false) {
				const result = step(this, next);
				if (result.done) return text;
				const value = result.value;
				if (!first) text += glue;
				if (value === undefined || value === null) continue;
				try {
					text += `${value}`;
				} catch (error) {
					fail(this, error);
				}
			}
		},
		[dispose]() {
			const method = getMethod(this, "return");
			if (method) call(this, method);
		},
	};

	const closeAsync = async iterator => {
		const method = getMethod(iterator, "return");
		if (method) await call(iterator, method, undefined);
	};
	const asyncIterators = {
		[asyncDispose]() { return closeAsync(this); },
	};

	// ---- SuppressedError ----

	const SuppressedError = function SuppressedError(error, suppressed, message) {
		const result = message === undefined ? construct(Error, new.target ?? SuppressedError)
			: construct(Error, new.target ?? SuppressedError, message);
		define(result, "error", error);
		define(result, "suppressed", suppressed);
		return result;
	};
	SuppressedError.__proto__ = Error;
	SuppressedError.prototype.__proto__ = Error.prototype;
	define(SuppressedError.prototype, "name", "SuppressedError");
	define(SuppressedError.prototype, "message", "");
	defineProperty(SuppressedError, "prototype", {__proto__: null, writable: false});

	// ---- DisposableStack and AsyncDisposableStack ----

	const getDisposeMethod = (value, async) => {
		if (!isObject(value)) throw new TypeError("not an object");
		let method;
		if (async) {
			method = getMethod(value, asyncDispose);
			if (method) return method;
		}
		method = getMethod(value, dispose);
		if (!method) throw new TypeError("property is not a function");
		// The result of a sync method is not awaited.
		return async ? function() { call(this, method); } : method;
	};

	const combine = (failure, error) => ({error: failure ? new SuppressedError(error, failure.error) : error});

	const resourcesOf = (resources, name) => {
		if (!resources) throw new ReferenceError(name + " has been disposed");
		return resources;
	};
	const use = (resources, value, async) => {
		if (value !== undefined && value !== null) append(resources, {value, method: getDisposeMethod(value, async)});
		else if (async) append(resources, {method: undefined});
		return value;
	};
	const adopt = (resources, value, method) => {
		if (typeof method !== "function") throw new TypeError("not a function");
		append(resources, {value: undefined, method: () => call(undefined, method, value)});
		return value;
	};
	const defer = (resources, method) => {
		if (typeof method !== "function") throw new TypeError("not a function");
		append(resources, {value: undefined, method});
	};

	const DisposableStack = class DisposableStack {
		#resources = [];
		get disposed() { return !this.#resources; }
		use(value) { return use(resourcesOf(this.#resources, "DisposableStack"), value, false); }
		adopt(value, onDispose) { return adopt(resourcesOf(this.#resources, "DisposableStack"), value, onDispose); }
		defer(onDispose) { defer(resourcesOf(this.#resources, "DisposableStack"), onDispose); }
		move() {
			const resources = resourcesOf(this.#resources, "DisposableStack");
			const stack = new DisposableStack();
			stack.#resources = resources;
			this.#resources = undefined;
			return stack;
		}
		dispose() {
			const resources = this.#resources;
			if (!resources) return;
			this.#resources = undefined;
			let failure;
			for (let i = resources.length - 1; i >= 0; i--) {
				const {value, method} = resources[i];
				try {
					call(value, method);
				} catch (error) {
					failure = combine(failure, error);
				}
			}
			if (failure) throw failure.error;
		}
	};

	const AsyncDisposableStack = class AsyncDisposableStack {
		#resources = [];
		static async #dispose(stack) {
			const resources = stack.#resources;
			if (!resources) return;
			stack.#resources = undefined;
			let failure, needsAwait = false, hasAwaited = false;
			for (let i = resources.length - 1; i >= 0; i--) {
				const {value, method} = resources[i];
				if (!method) {
					needsAwait = true;
					continue;
				}
				try {
					const result = call(value, method);
					hasAwaited = true;
					await result;
				} catch (error) {
					failure = combine(failure, error);
				}
			}
			if (needsAwait && !hasAwaited) await undefined;
			if (failure) throw failure.error;
		}
		get disposed() { return !this.#resources; }
		use(value) { return use(resourcesOf(this.#resources, "AsyncDisposableStack"), value, true); }
		adopt(value, onDisposeAsync) { return adopt(resourcesOf(this.#resources, "AsyncDisposableStack"), value, onDisposeAsync); }
		defer(onDisposeAsync) { defer(resourcesOf(this.#resources, "AsyncDisposableStack"), onDisposeAsync); }
		move() {
			const resources = resourcesOf(this.#resources, "AsyncDisposableStack");
			const stack = new AsyncDisposableStack();
			stack.#resources = resources;
			this.#resources = undefined;
			return stack;
		}
		disposeAsync() { return AsyncDisposableStack.#dispose(this); }
	};

	for (const [stack, key, name] of [[DisposableStack, dispose, "dispose"], [AsyncDisposableStack, asyncDispose, "disposeAsync"]]) {
		define(stack.prototype, key, stack.prototype[name]);
		define(stack.prototype, toStringTag, stack.name, {writable: false});
	}

	// ---- DOMException ----

	const codes = ["INDEX_SIZE_ERR", "DOMSTRING_SIZE_ERR", "HIERARCHY_REQUEST_ERR", "WRONG_DOCUMENT_ERR",
		"INVALID_CHARACTER_ERR", "NO_DATA_ALLOWED_ERR", "NO_MODIFICATION_ALLOWED_ERR", "NOT_FOUND_ERR",
		"NOT_SUPPORTED_ERR", "INUSE_ATTRIBUTE_ERR", "INVALID_STATE_ERR", "SYNTAX_ERR", "INVALID_MODIFICATION_ERR",
		"NAMESPACE_ERR", "INVALID_ACCESS_ERR", "VALIDATION_ERR", "TYPE_MISMATCH_ERR", "SECURITY_ERR", "NETWORK_ERR",
		"ABORT_ERR", "URL_MISMATCH_ERR", "QUOTA_EXCEEDED_ERR", "TIMEOUT_ERR", "INVALID_NODE_TYPE_ERR", "DATA_CLONE_ERR"];
	const codeOfName = {
		__proto__: null, IndexSizeError: 1, HierarchyRequestError: 3, WrongDocumentError: 4, InvalidCharacterError: 5,
		NoModificationAllowedError: 7, NotFoundError: 8, NotSupportedError: 9, InUseAttributeError: 10,
		InvalidStateError: 11, SyntaxError: 12, InvalidModificationError: 13, NamespaceError: 14, InvalidAccessError: 15,
		TypeMismatchError: 17, SecurityError: 18, NetworkError: 19, AbortError: 20, URLMismatchError: 21,
		QuotaExceededError: 22, TimeoutError: 23, InvalidNodeTypeError: 24, DataCloneError: 25,
	};
	const DOMException = class DOMException extends Error {
		#name;
		#message;
		constructor(message = "", name = "Error") {
			message = `${message}`;
			name = `${name}`;
			super();
			this.#name = name;
			this.#message = message;
		}
		get name() { return this.#name; }
		get message() { return this.#message; }
		get code() { return codeOfName[this.#name] ?? 0; }
	};
	for (const name of ["name", "message", "code"]) defineProperty(DOMException.prototype, name, {__proto__: null, enumerable: true});
	for (let i = 0; i < codes.length; i++)
		for (const target of [DOMException, DOMException.prototype])
			define(target, codes[i], i + 1, {enumerable: true, writable: false, configurable: false});
	define(DOMException.prototype, toStringTag, "DOMException", {writable: false});

	// ---- the call sites of Error.prepareStackTrace ----

	class CallSite {
		#site;
		constructor(...site) { this.#site = site; }
		getFunction() { return this.#site[0]; }
		getFunctionName() { return this.#site[1]; }
		getFileName() { return this.#site[2]; }
		getLineNumber() { return this.#site[3]; }
		getColumnNumber() { return this.#site[4]; }
		isNative() { return this.#site[5]; }
	}
	define(CallSite.prototype, toStringTag, "CallSite", {writable: false});

	return [iterators.chunks, iterators.windows, iterators.includes, iterators.join, iterators[dispose],
		asyncIterators[asyncDispose], SuppressedError, DisposableStack, AsyncDisposableStack, DOMException,
		(func, name, file, line, column, native) => new CallSite(func, name, file, line, column, native)];
})
