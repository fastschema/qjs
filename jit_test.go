//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs_test

import (
	"context"
	"errors"
	"fmt"
	"runtime"
	"strconv"
	"sync"
	"testing"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

const hasJIT = runtime.GOARCH != "arm"

// withAndWithoutJIT runs a test with the just-in-time compiler, without it, and when the system
// does not allow memory for machine code.
func withAndWithoutJIT(t *testing.T, option qjs.Option, test func(t *testing.T, rt *qjs.Runtime)) {
	t.Helper()

	t.Run("on", func(t *testing.T) { test(t, newTestRuntime(t, option)) })
	t.Run("no memory", func(t *testing.T) {
		rt := newTestRuntime(t, option)
		rt.LimitCode(0)
		test(t, rt)
	})
	t.Run("off", func(t *testing.T) {
		off := option
		off.DisableJIT = true
		rt := newTestRuntime(t, off)
		test(t, rt)
		assert.Zero(t, rt.CodeSize())
	})
}

func TestJITIsUsed(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	assert.Equal(t, "3", evalText(t, rt, "1 + 2"))
	assert.Zero(t, rt.CodeSize(), "code that runs once needs no compiler")

	assert.Equal(t, "199990000", evalText(t, rt, "{ let s = 0; for (let i = 0; i < 20000; i++) s += i; s }"))
	assert.Equal(t, hasJIT, rt.CodeSize() > 0)
}

// The system can allow each thread to either write or run machine code. New threads run what others have compiled,
// compile more, and use two runtimes in turn.
func TestJITTwoRuntimesInNewThreads(t *testing.T) {
	first, second := newTestRuntime(t, qjs.Option{}), newTestRuntime(t, qjs.Option{})

	for i := range 20 {
		done := make(chan struct{})

		go func() {
			defer close(done)
			// The thread ends with the goroutine, so the next one gets another.
			runtime.LockOSThread()

			code := fmt.Sprintf(`{
				globalThis.sum ??= (n) => { let s = 0; for (let i = 0; i < n; i++) s += i %% 7; return s };
				const other%d = (n) => { let s = ""; for (let i = 0; i < n; i++) s = (s + i).slice(-5); return s };
				sum(20000) + " " + other%d(20000)
			}`, i, i)

			for range 3 {
				assert.Equal(t, "59997 19999", evalText(t, first, code))
				assert.Equal(t, "59997 19999", evalText(t, second, code))
			}
		}()
		<-done
	}

	assert.Equal(t, hasJIT, first.CodeSize() > 0)
}

// Each script becomes hot and uses another part of the compiler.
func TestJITResults(t *testing.T) {
	scripts := map[string][2]string{
		"numbers":  {"let s = 0; for (let i = 0; i < 9999; i++) s = (s * 3 + i / 4) % 1000003; s.toFixed(3)", "128307.750"},
		"overflow": {"let s = 2147483000; for (let i = 0; i < 2000; i++) s += 1; s", "2147485000"},
		"objects": {`
			class Point { constructor(x, y) { this.x = x; this.y = y; } get sum() { return this.x + this.y } add(p) { return new Point(this.x + p.x, this.y + p.y) } }
			class Named extends Point { constructor(x) { super(x, 1); this.name = "n" + x } }
			let p = new Point(0, 0); for (let i = 0; i < 3000; i++) p = p.add(i % 3 ? new Point(i, 1) : new Named(i));
			[p.sum, p instanceof Point].join()`, "4501500,true"},
		"let in closures": {"let n = 0, s = ''; const f = (x) => { n += x; return () => n }; for (let i = 0; i < 4000; i++) { f(i); if (i === 9) s += f('a')(), n = 0 } s + f(0.5)()", "45a7997955.5"},
		"early reads":     {"let n = 0; for (let i = 0; i < 4000; i++) { const f = () => z; try { if (i % 9 === 0) f() } catch (e) { n++ } let z = i; n += f() & 1 } n", "2445"},
		"many locals": {`
			const names = Array.from({ length: 420 }, (_, i) => "v" + i);
			const many = new Function("n", "let " + names.map((name, i) => name + " = " + (i % 3 ? i : "'" + i + "'")).join(", ") +
				"; let s = 0; for (let i = 0; i < n; i++) { v1 = v2 + i; v419 = v1 + 0.5; v300 = v0 + i; s += v419 + v300.length + v1 } return [s, v300, v419, " +
				names.slice(3, 300).join(" + '' + ") + "].join()");
			let last; for (let i = 0; i < 30; i++) last = many(300); last.slice(0, 30)`, "92140,0299,301.5,3456789101112"},
		"values of each kind in far locals": {`
			const values = ["1", "1.5", "'s' + k", "[k]", "{ a: k }", "null", "undefined", "true", "10n", "Symbol.iterator"];
			const f = new Function("k", "n", "let " + Array.from({ length: 200 }, (_, i) => "v" + i + " = " + values[i % 10]).join(", ") +
				"; let t = 0; for (let i = 0; i < n; i++) { v190 = v10 + i; v191 = v191 * 2 % 77; v192 = v2 + i; v193 = [v2, v193.length]; " +
				"v194 = { a: v194.a + 1, b: v193 }; v195 = i & 1 ? v194 : v5; v198 = v198 + 1n; [v196, v197] = [v197, v196]; v181 += v190; " +
				"t += v190 + v191 + v192.length + v194.a + (v195 ? 1 : 0) + Number(v198 & 7n) } " +
				"return [t, v181, v192, v193, v194.a, v196, v197, v198, typeof v199, v150, v162].join()");
			let out = ""; for (let k = 0; k < 40; k++) out = f(k, 100); out`, "18733,5051.5,s3999,s39,2,139,,true,110,symbol,1,s39"},
		"remainders": {`
			const mod = (a, b) => a % b, values = [0, -0, 1, -1, 2.5, 7, 1e7, -1e7, 1e12 + 977, -1e12 - 977, 2 ** 31, -(2 ** 31), 2 ** 53, -(2 ** 53), 2 ** 53 + 2, 2 ** 64, 5e-324, 1e308, Infinity, -Infinity, NaN];
			let out;
			for (let k = 0; k < 60; k++) { out = 0; for (const a of values) for (const b of values) { const r = mod(a, b); out = (out * 31 + (Object.is(r, -0) ? 5 : r !== r ? 7 : r % 1000003 * 8)) % 2147483647 } } out`, "916278215"},
		"remainders of unknown integers": {`
			const sum = (data, n) => { let s = 0; for (let i = 0; i < n; i++) { s += i * data[i]; s = s % 1000 } return s };
			let t = 0; for (const data of [new Uint8Array(3000).fill(7), new Int32Array(3000).fill(-3), new Float64Array(3000).fill(0.5), new Int32Array(3000).fill(1 << 30)]) for (let i = 0; i < 4; i++) { const s = sum(data, 3000); t += s + (Object.is(s, -0) ? 5 : 0) } t`, "1000"},
		"instanceof with many kinds of objects": {`
			class A {} class B extends A {} class C extends B {} class D {} class E extends D {} function F() {}
			const bare = Object.create(null), proxy = new Proxy(new B, {}), other = new Proxy({}, { getPrototypeOf() { return B.prototype } });
			const all = [new A, new B, new C, new D, new E, new F, {}, [], bare, () => 1, 1, "s", null, undefined, proxy, other, new Date, Object.create(new C), Object.create(proxy), Object.create(bare)];
			const bits = (x) => (x instanceof A) + 2 * (x instanceof B) + 4 * (x instanceof D);
			const name = (x) => { if (x instanceof F) return "F"; if (x instanceof A) return "A"; return x instanceof D ? "D" : "-" };
			const list = () => all.map((x) => name(x) + bits(x)).join("");
			for (let i = 0; i < 9000; i++) { const x = all[i * 7 % all.length]; bits(x); name(x) }
			let out = list(); Object.setPrototypeOf(E.prototype, B.prototype); out += list(); F.prototype = A.prototype; for (let i = 0; i < 300; i++) list(); out + list()`, "A1A3A3D4D4F0-0-0-0-0-0-0-0-0A3A3-0A3A3-0A1A3A3D4A3F0-0-0-0-0-0-0-0-0A3A3-0A3A3-0F1F3F3D4F3-0-0-0-0-0-0-0-0-0F3F3-0F3F3-0"},
		"functions that a hot place calls a few times": {`
			const pad = (n) => "if (a > 1e9) { " + "b += a * 2 - b; ".repeat(n) + "}";
			const make = (n, rest) => new Function("a", "b", "c", pad(n) + rest);
			const few = [3, 30, 90].flatMap((n) => [make(n, "return a + b"), make(n, "if (a % 3 === 0) throw new Error('e' + a); return [a, b, c].length"), make(n, "return arguments.length + a"),
			  make(n, "this.a = a; this.b = b; if (a % 5 === 0) return { a: -1 }"), make(n, "return new.target ? 1 : a < 1 ? 0 : 1 + this.f(a - 1)")]);
			class Base { constructor(a) { this.a = a; this.t = new.target.name } } class Sub extends Base { constructor(a) { super(a + 1); this.b = a } }
			function* gen(a) { yield a; yield a + 1 }
			let out = 0, text = "";
			const call = (i) => {
			  const k = i % few.length, f = few[k]; let r = 0;
			  try { r = k % 5 === 3 ? new f(i, 2).a : k % 5 === 4 ? f.call({ f: few[4] }, i % 7) : f(i, 1, 2, 3) } catch (e) { r = e.message.length }
			  return r + new Sub(i).a + f.length + (i % 50 ? 0 : [...gen(i)][1]);
			};
			for (let i = 0; i < 12000; i++) { out += call(i); if (i % 1000 === 7) text += new Sub(i).t + call(i) + " " }
			out + text.trim()`, "116698295Sub22 Sub2022 Sub4022 Sub6022 Sub8022 Sub10022 Sub12022 Sub14022 Sub16022 Sub18022 Sub20022 Sub22022"},
		"strings that are cut again and again": {`
			const H = (s) => { let h = 7; for (let i = 0; i < s.length; i++) h = Math.imul(h, 31) + s.charCodeAt(i) | 0; return h };
			const narrow = Array.from({ length: 1100 }, (_, i) => "word" + i + (i % 7 ? " " : "\n")).join(""), wide = narrow.slice(0, 3000) + "\u4f60\ud83d\ude00\u0111" + narrow.slice(3000);
			let out = 0, n = 0;
			const add = (x) => { n++; out = Math.imul(out, 33) + (typeof x === "string" ? H(x) : Number(x)) | 0 };
			const uses = [(s) => s, (s) => s + "x", (s) => "x" + s, (s) => s === s.slice(0, -1) + s.at(-1), (s) => s < narrow, (s) => new Map([[s, 1]]).get(s.slice(0, 9) + s.slice(9)), (s) => [s, 1, s].join("-"),
			  (s) => JSON.stringify(s), (s) => s.toUpperCase(), (s) => s.indexOf("word9"), (s) => s.split("\n", 1)[0], (s) => s.split("", 3).length + s.split("absent")[0].length + s.split(s).length + s.split().length, (s) => s.split("\n").length, (s) => ({ [s]: 5 })[s], (s) => s[5] + s[s.length - 1] + s[s.length], (s) => s.replace(/o/g, "0"), (s) => s.trimEnd(),
			  (s) => s ? 1 : 0, (s) => isNaN(s), (s) => (/\w\w/.exec(s) || { input: "" }).input, (s) => /^word\d+|^./s.test(s), (s) => [...s].length, (s) => s.concat(s), (s) => [s, s].join("!"), (s) => new Set([s, s.slice(0)]).size, (s) => s.charCodeAt(1e9), (s) => s.codePointAt(3), (s) => Math.sign(s.localeCompare(narrow)), (s) => s.slice(-9).isWellFormed()];
			for (const text of [narrow, wide]) {
			  for (const cut of [(s, k) => s.substring(k), (s, k) => s.slice(k), (s, k) => s.substr(k), (s, k) => s.slice(0, -k), (s, k) => s.substring(k, s.length - k)]) {
			    let s = text, i = 0, old = "";
			    while (s.length > 40) {
			      const re = /^(\w+)\s|^[^]/u, m = i % 2 ? re.exec(s) : s.match(re), k = m ? m[0].length : 1; add(m ? m[0] : "-"); add(s.split("\n", 1)[0]); add(s.charCodeAt(0)); add(s.length);
			      if (i % 9 === 0) { add(uses[i / 9 % uses.length](s)); add(H(s)); if (old) add(H(old)); old = s }
			      s = cut(s, k); i++;
			    }
			    add(s);
			  }
			}
			for (const reads of [0, 2, 40]) {
			  let s = narrow + wide, all = [];
			  for (let i = 0; i < 150; i++) { s = s.substring(5); add(/^\w*/.test(s)); for (let k = 0; k < reads; k++) { add(s.charCodeAt(k)); add(s[k] === s.charAt(k) && s.at(-1 - k) === s[s.length - 1 - k]) } if (i % 30 === 9) all.push(s) }
			  const text = all.reduce((a, b) => a + b.slice(0, 5000) + a.slice(0, 50) + b); add(text); add(all.map((x) => x.startsWith("ord") + x.endsWith("x") + x.includes("word1000", 9)).join());
			}
			const re = /\w+\s?/y; let t = wide; for (let i = 0; i < 300; i++) { re.lastIndex = 2; const m = re.exec(t); add(m ? m[0] + m.index + re.lastIndex : "no"); add(re.test(t)); t = t.slice(3) }
			n + " " + out`, "59828 302339037"},
		"closures of the same code": {`
			const make = (t) => { const fits = (w) => w.length <= t.width; return { ask: (o) => fits(o.name), fits } };
			let n = 0; const all = [];
			for (let i = 0; i < 4000; i++) { const m = make({ width: i % 2 ? 3 : 2.5 }); all.push(m); for (let k = 0; k < 4; k++) n += m.ask({ name: "n" + i }) + m.ask({ name: [i] }) }
			for (const m of all) n += m.fits("abc"); n`, "18220"},
		"super": {`
			class A { #p = 1; constructor(v) { this.v = v } get() { return this.v + this.#p } }
			class B extends A { constructor(v) { super(v); this.w = 2 } get() { return super.get() + this.w } }
			class C extends B {}
			let s = 0; for (let i = 0; i < 3000; i++) s += new C(i).get() + new B(1).get(); s`, "4519500"},
		"methods that change": {`
			const out = [], run = (o) => { let s = 0; for (let i = 0; i < 2000; i++) s += o.m() + o.n(); return s };
			const ways = [(P) => { P.m = () => 2 }, (P) => { P["m" + ""] = () => 3 }, (P) => { Object.defineProperty(P, "m", { value: () => 4 }) },
				(P) => { Object.defineProperty(P, "m", { get: () => () => 5 }) }, (P) => { Object.assign(P, { m: () => 6 }) },
				(P) => { Reflect.set({}, "m", () => 7, P) }, (P) => { delete P.m; Object.setPrototypeOf(P, { m: () => 8 }) }, (P) => { new Proxy(P, {}).m = Math.max }];
			for (const way of ways) {
				class A { m() { return 1 } n() { return this.m() * 10 } } class B extends A { n() { return super.n() + 100 } }
				const a = new A(), b = new B(), before = run(a) + run(b);
				way(A.prototype); out.push(before, run(a), run(b));
			}
			function P() { this.v = 1 } P.prototype.f = () => 1;
			const p = new P(), fs = [() => 1, function () { return this.v * 2 }, () => 3]; let t = 0;
			for (let i = 0; i < 3000; i++) { if (i % 7 === 0) P.prototype.f = fs[i % 3]; t += p.f() }
			[...out, t].join()`, "244000,44000,244000,244000,66000,266000,244000,88000,288000,244000,110000,310000,244000,132000,332000,244000,154000,354000,244000,176000,376000,244000,-Infinity,-Infinity,5997"},
		"results that nobody reads": {`
			const id = (o) => o;
			function one(a) { const x = a[a.length - 1].v; a.pop(); return x.s }
			function two(a) { const x = a[a.length - 1].v; id(a.pop()); return x.s }
			function make(t) { function c(w) { return w.length <= t.width } return { a(o) { return c(o.name) } } }
			const mk = (i) => [{ v: { s: i, t: "t" + i } }]; let n = 0;
			for (let i = 0; i < 3000; i++) n += one(mk(i)) + two(mk(i));
			for (let i = 0; i < 3000; i++) { const m = make({ width: i % 2 ? 3 : 2.5 }); n += m.a({ name: "n" + i }) + m.a({ name: [i] }) } n`, "9000055"},
		"elements at the end of an array": {`
			const fill = (n, f) => { const a = new Array(n); for (let i = 0; i < n; i++) a[i] = f(i); return a }, put = (a, v) => { try { a[a.length] = v } catch (e) { if (e.name !== "TypeError") throw e } return a };
			let s = ""; for (let k = 0; k < 900; k++) { const a = fill(k % 9, (i) => i % 2 ? i : "x" + i), b = []; for (let i = 0; i < 5; i++) b[i] = i / 2; if (k > 895) s += a.join("") + a.length + b.join("") + ";" }
			const frozen = Object.freeze([1]), fixed = Object.defineProperty([1, 2], "length", { writable: false });
			for (let k = 0; k < 900; k++) { put(frozen, k); put(fixed, k); put([1], k) } s + [frozen.length, fixed.length, put([1], 2).length]`, "x01x23x4500.511.52;x01x23x45600.511.52;x01x23x45x6700.511.52;x01x23x45x67800.511.52;1,2,2"},
		"bits of big numbers": {`
			const f = [(x) => x & 0xffffffff, (x) => x ^ 0xd3a2646c, (x) => (x ^ 0xffffffff) >>> 0, (x) => x | 1e10, (x) => x & 1e300, (x) => x | NaN];
			const last = (() => { let v; return { set(x) { const a = [v = x, v]; return (v = a)[0] }, get: () => v } })();
			let h = 0x811c9dc5, s = ""; for (let i = 0; i < 3000; i++) { h ^= i; h = (h + (h << 1) + (h << 4) + (h << 7) + (h << 8) + (h << 24)) >>> 0; const r = f.map((g) => g(h * 5)); last.set(i % 2 ? r : "v" + i); if (i > 2997) s += r + "/" + last.get().length + ";" } s`, "-181247608,646972900,181247607,-180623992,0,-181247608/2;-652985919,179723693,652985918,-585105983,0,-652985919/2;"},
		"maps and sets": {`
			const use = (m, k, v) => { const old = m.get(k), had = m.has(k); m.set(k, v); m.get(k); return [had, old, m.get(k) === v].join() };
			const m = new Map(), t = new Set(), w = new WeakMap(), key = {}, keys = [-0, 1.5, NaN, "a", null, undefined, true, key], call = (o) => { try { return o.get(1) } catch (e) { return e.name } };
			let s = ""; for (let i = 0; i < 3000; i++) { const r = use(m, keys[i % 8], i % 3 ? i : "v" + i), n = t.add(i % 5).add("k" + i % 3).size; w.set(key, [i]); if (i > 2990) s += r + n + t.has(i % 9) + w.get(key)[0] + ";"; if (i % 100 === 0) m.delete("a") }
			const others = [new Map([[1, 2]]), { get: () => 3 }, new Set(), new (class extends Map { get(k) { return "own" + super.get(k) } })([[1, 4]])]; for (let i = 0; i < 2000; i++) { const r = call(others[i % 4]); if (i > 1995) s += r + "," } s + Object.is([...m.keys()][0], 0) + m.size`, "true,2983,true8true2991;true,2984,true8true2992;true,v2985,true8false2993;true,2986,true8false2994;" +
			"true,2987,true8false2995;true,v2988,true8false2996;true,2989,true8true2997;true,2990,true8true2998;" +
			"true,v2991,true8true2999;2,3,TypeError,own4,true8"},
		"bits of values that are no numbers": {`
			const f = (a, b) => [a | 0, a | true, a & b, a ^ b, a << true, a >>> b, ~a].join(), v = [undefined, null, true, false, 7, -3.5];
			let s = ""; for (let i = 0; i < 3000; i++) { const r = f(v[i % 6], v[i % 5]); if (i > 2990) s += r + ";" } s`, "0,1,0,0,0,0,-1;7,7,1,6,14,3,-8;-3,-3,0,-3,-6,4294967293,2;0,1,0,7,0,0,-1;0,1,0,0,0,0,-1;" +
			"1,1,0,1,2,1,-2;0,1,0,1,0,0,-1;7,7,0,7,14,7,-8;-3,-3,5,-6,-6,33554431,2;"},
		"methods that a generator yields": {`
			class A { m() { return 1 } n(x) { return x } *all() { yield this.m; const k = this.n; for (let i = 0; i < 3; i++) yield k; yield* [this.m] } }
			function* two(o, n) { for (let i = 0; i < n; i++) { const f = o.m, g = o.n; yield f; yield i; yield g } }
			const names = (it) => { let s = ""; for (const f of it) s += typeof f === "function" ? f.name : f; return s }, a = new A();
			let s; for (let i = 0; i < 3000; i++) s = names(a.all()) + names(two(a, 2)); s`, "mnnnmm0nm1n"},
		"loops over iterators": {`
			let closed = 0, s = 0;
			function* g(n) { try { for (let i = 0; i < n; i++) yield i } finally { closed++ } }
			for (let i = 0; i < 2000; i++) { for (const x of g(5)) { if (x === 3) break; s += x } for (const [k, v] of [[1, 2], [3, i]]) s += k + v; for (const k in { a: 1, b: 2 }) s += k.length }
			[s, closed].join()`, "2021000,2000"},
		"switch and finally": {`
			let n = 0, s = 0;
			const f = (k) => { try { switch (k) { case "a": return 1; case "b": throw 2; case null: break; default: return 3 } } catch (e) { return e } finally { n++ } return 4 };
			for (let i = 0; i < 4000; i++) s += f(["a", "b", null, "x" + i][i % 4]); [s, n].join()`, "10000,4000"},
		"array callbacks": {`
			const a = [5, , 3, 8, 1], o = { k: 2 }; let s = 0, log = "";
			for (let i = 0; i < 2000; i++) {
				a.forEach((v, k, all) => { s += v * k + all.length }); s += a.map(function (v) { return v * this.k }, o).length;
				s += a.filter(v => v > 2).length + a.reduce((x, y) => x + y) + a.reduceRight((x, y) => x - y, 100) + a.findIndex(v => v === undefined) + a.findLast(v => v > 4);
				if (!a.every(v => v) || a.some(v => v > 9) || a.find(v => v === 3) !== 3) s = NaN;
			}
			class Sub extends Array {} const sub = Sub.from([1, 2]).map(v => v);
			for (let i = 0; i < 40; i++) try { [1].forEach(function cb() { throw new Error("x") }) } catch (e) { log = e.stack.split("\n").slice(0, 2).map(l => l.trim().split(" (")[0] + l.includes("native")).join() }
			[s, sub instanceof Sub, log].join()`, "342000,true,at cbfalse,at forEachtrue"},
		"sort": {`
			const key = (i) => (i * 7919) % 101, a = Array.from({ length: 150 }, (_, i) => ({ k: key(i) >> 1, i })); let ok = 0, calls = 0;
			for (let n = 0; n < 60; n++) { const b = a.slice(0, n * 2 + 2).sort((x, y) => { calls++; return x.k - y.k }); if (b.every((v, i) => !i || b[i - 1].k < v.k || b[i - 1].k === v.k && b[i - 1].i < v.i)) ok++ }
			[ok, calls < 30000, [3, 1, 2].sort((x, y) => x > y), [3, undefined, 1].sort((x, y) => x - y).length, [10, 9, 1].sort()].join()`, "60,true,1,2,3,3,1,10,9"},
		"small functions": {`
			const list = { items: [3, 5, "x"], at(i) { return this.items[i] }, size() { return this.items.length } };
			const odd = (n) => n % 2, half = (n) => n / 2, pick = (a, b, c) => a ? b : c, set = (o, v) => { o.v = v }, name = (o) => o.name;
			let s = 0, t = "", o = {};
			for (let i = 0; i < 6000; i++) {
				const k = i * 3, x = i + 0.5;
				s += list.at(odd(i)) * k + half(i) + x + list.size();
				set(i > 5990 ? { a: 1 } : o, i); t = pick(odd(i), i, list.at(2));
				if (i > 5995) { s += pick(0, 1, 2.5); try { name(i & 1 ? null : o) } catch (e) { s += e.stack.split("\n")[0].includes("name") } }
			}
			[s, t, o.v].join()`, "242989512,5999,5990"},
		"literals": {`
			const make = (i) => ({ id: i, name: "n" + i, list: [i, i + 0.5, "x", null], next: { a: i & 1 ? i : "odd" } });
			let s = 0, o; for (let i = 0; i < 6000; i++) { o = make(i); o.list.push(i); o.extra = 1; s += o.list.length + o.list[1] + (o.next.a === i ? 1 : 0) }
			const empty = []; empty[2] = 1;
			[s, JSON.stringify(o), Object.keys(o).length, empty.length].join()`, `18033000,{"id":5999,"name":"n5999","list":[5999,5999.5,"x",null,5999],"next":{"a":5999},"extra":1},5,3`},
		"names of closures": {`
			let names = ""; for (let i = 0; i < 2000; i++) { const f = () => i; let g = function () {}; const o = { m: () => 1, ["k" + 1]: () => 2 }; names = [f.name, g.name, o.m.name, o.k1.name, (() => 1).name, f()].join("|") }
			names`, "f|g|m|k1||1999"},
		"elements of arguments": {`
			function join() { let s = ""; for (let i = arguments.length - 1; i >= 0; i--) s += arguments[i] + "-"; return s }
			function second(a) { return arguments[1] } function at(i) { return arguments[i] }
			// This code is strict, and the code of these two is not.
			const changed = new Function("a", "b", "a = 'new'; arguments[1] = 'set'; return [arguments[0], b, arguments.length, arguments[5]].join()");
			const object = new Function("const a = arguments; return [a.callee.name, Object.prototype.toString.call(a), a.length, [...a].join(), Object.keys(a)].join('/')");
			function released(o) { const first = arguments[0]; o = null; return first.v }
			let r; for (let i = 0; i < 2000; i++) r = [join(), join(i), join(i, "b", 1.5), second(1), second(1, i), at(2, 3, i), at(-1), at(9), changed(1), changed(1, 2, 3), object(), object(i, "x"), released({ v: i })];
			r.join(" ")`, ` 1999- 1.5-b-1999-  1999 1999   new,,1, new,set,3, anonymous/[object Arguments]/0// anonymous/[object Arguments]/2/1999,x/0,1 1999`},
		"JSON": {`
			const rows = Array.from({ length: 300 }, (_, i) => i % 7 ? { id: i, "1": -i / 8, name: "é" + i, tags: ["a\\n", i] } : { name: null, id: i, more: { id: [i], ok: i > 9 } });
			const text = JSON.stringify(rows), again = JSON.parse(text);
			again[1].extra = 1; delete again[2].id; again[3].id = "x";
			const errors = ["[1,]", '{"a":1,}', "01", "1.", '{"a" 1}', "nullx", "[1} ", '"a', "", "[1 2]"].map((t) => { try { return JSON.parse(t) } catch (e) { return e.name } });
			const same = JSON.parse('{"a":1,"b":{"a":1,"b":2},"a":{"b":3,"a":4},"__proto__":5}');
			const many = JSON.parse("{" + rows.map((r, i) => '"k' + i + '":' + i).join() + ',"k0":"last"}');
			[JSON.stringify(JSON.parse(text)) === text, new Set(errors).size, errors[0], JSON.stringify(same), Object.keys(many).length, many.k0, many.k299, Object.is(JSON.parse("-0"), -0), JSON.parse("[1e3,0.1,123456789012345678901,2147483648]")].join()`,
			`true,1,SyntaxError,{"a":{"b":3,"a":4},"b":{"a":1,"b":2},"__proto__":5},300,last,299,true,1000,0.1,123456789012345680000,2147483648`},
		"closures": {"const c = () => { let n = 0; return () => ++n }; const f = c(), g = c(); for (let i = 0; i < 5000; i++) { f(); if (i & 1) g() } [f(), g()].join()", "5001,2501"},
		"exceptions": {`
			let caught = 0, last = 0; function f(i) { if (i % 7 == 0) throw new Error("e" + i); return i }
			for (let i = 0; i < 5000; i++) try { last = f(i) } catch (e) { caught++; last = e.message } finally { caught += 0.5 } [caught, last].join()`, "3215,4999"},
		"generators":          {"function* g(n) { for (let i = 0; i < n; i++) yield i * 2 } let s = 0; for (let k = 0; k < 20; k++) for (const x of g(300)) s += x; s", "1794000"},
		"arguments":           {"function f() { let s = 0; for (let i = 0; i < arguments.length; i++) s += arguments[i]; return s } function g() { return f.apply(null, arguments) } let s = 0; for (let i = 0; i < 2000; i++) s += g(i, 1, 2, 3) + f(1); s", "2013000"},
		"arguments and names": {"class T { f(a, b, c) { return a + b + c } g(x) { return this.f.apply(this, arguments) } h(x, y) { x = 1; return this.f.apply(this, arguments) } } const t = new T; let s = 0; for (let i = 0; i < 9000; i++) s += t.g(i, 1, 2) + t.h(i, 1.5, '').length; s", "40575393"},
		"strings":             {"let s = ''; for (let i = 0; i < 3000; i++) s += String.fromCharCode(97 + i % 26); let n = 0; for (let i = 0; i < s.length; i++) n += s[i] === 'a' ? 1 : 0; [s.length, n].join()", "3000,116"},
		"arrays":              {"const a = []; for (let i = 0; i < 4000; i++) a[i] = i; let s = 0; for (const x of a.map(x => x * 2).filter(x => x % 3 == 0)) s += x; s", "5334666"},
		"elements of Array.prototype": {`
			const empty = []; function get(a, i) { return a[i] } function rest(i, ...r) { return r[i] } function read(to) { to.push(get(empty, 0), get([5], 0), rest(0), rest(0, 6)) }
			const out = []; for (let i = 0; i < 9000; i++) { get(empty, 0); rest(0) }
			read(out); Array.prototype[0] = -1; read(out); Array.prototype.length = 0; read(out); out.map(String).join()`, "undefined,5,undefined,6,-1,5,-1,6,undefined,5,undefined,6"},
		"other realm of types": {"function f(a, b) { return a + b } let s = ''; for (let i = 0; i < 3000; i++) { s = f(i, 1); s = f(0.5, i); s = f('x', i); s = f(null, i); s = f(undefined, i) } String(s)", "NaN"},
	}

	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		for name, script := range scripts {
			t.Run(name, func(t *testing.T) {
				for range 3 {
					assert.Equal(t, script[1], evalText(t, rt, "{"+script[0]+"}"))
				}
			})
		}
	})
}

// What scripts see of classes that extend others is the same in hot code, also after a class or a
// prototype gets another parent. want: some of the lines, the others are those without the JIT.
func TestJITClasses(t *testing.T) {
	sameWithoutJIT(t, map[string]jitScript{
		"super with arguments": {`
			class Person { constructor(name, age) { this.name = name; this.age = age } hello() { return "I am " + this.name } }
			class Writer extends Person { #books; constructor(name, ...rest) { super(name, rest.length); this.#books = rest } get books() { return this.#books.length } hello() { return super.hello() + "!" } }
			class Poet extends Writer { lines = this.age * 10; }
			for (let i = 0; i < 3000; i++) { const p = new Poet("Alice" + i % 3, i, [i], "x"); if (i % 999 === 0) out.push(p.hello(), p.lines, p.books, Object.keys(p).join()) }`,
			"I am Alice0!"},
		"new.target": {`
			class Base { constructor() { this.by = new.target.name } }
			class A extends Base { } class B extends A { constructor() { const make = () => super(); make(); this.same = new.target === B } }
			function Old() { } Old.prototype = { old: true };
			const targets = [Base, A, B, Old, class extends B { }, function Other() { }, Array, Map, class C5 { }];
			for (let i = 0; i < 4500; i++) { const o = Reflect.construct(B, [], targets[i % 9]); if (i > 4480) out.push(o.by, o.same, o.old, o instanceof B) }`,
			"Other"},
		"this before super": {`
			class Base { constructor(v) { this.v = v } }
			class Early extends Base { constructor(v) { if (v % 5 === 0) this.v = 1; if (v % 5 === 1) return { other: v }; if (v % 5 === 2) return 3; super(v); if (v % 5 === 3) super(v) } }
			for (let i = 0; i < 3000; i++) { try { const e = new Early(i); if (i > 2990) out.push(JSON.stringify(e)) } catch (e) { if (i > 2990) out.push(e.name + e.message + e.stack) } }`,
			"ReferenceError"},
		"another parent": {`
			class One { constructor() { this.from = 1 } m() { return "one" } } class Two { constructor() { this.from = 2 } m() { return "two" } }
			class Bob extends One { m() { return super.m() + super.extra } }
			for (let i = 0; i < 6000; i++) {
				if (i === 1000) Object.setPrototypeOf(Bob, Two);
				if (i === 2000) Object.setPrototypeOf(Bob.prototype, Two.prototype);
				if (i === 3000) Two.prototype.m = () => "new";
				if (i === 4000) Object.defineProperty(Two.prototype, "extra", { get() { return this.from + 0.5 } });
				if (i === 5000) Object.setPrototypeOf(Bob, null);
				let r; try { const b = new Bob(); r = b.from + b.m() } catch (e) { r = e.name } if (out.at(-1) !== r) out.push(r)
			}`,
			"1oneundefined\n2oneundefined\n2twoundefined\n2newundefined\n2new2.5\nTypeError"},
		"errors in parents": {`
			class Base { constructor(v) { if (v % 9 === 4) throw new RangeError("v" + v); this.v = v } } class Middle extends Base { } class Top extends Middle { constructor(v) { super(v, {}) } z = [1] }
			for (let i = 0; i < 3000; i++) try { new Top(i) } catch (e) { if (i > 2900) out.push(e.message + e.stack) }`,
			"Middle"},
	})
}

// A rest array is only made when a script can see it, and a call with a spread of it does not need it.
func TestJITRestArguments(t *testing.T) {
	sameWithoutJIT(t, map[string]jitScript{
		"elements": {`
			const len = (...r) => r.length, at = (i, ...r) => r[i], sum = (...r) => { let s = 0; for (let i = 0; i < r.length; i++) s += r[i]; return s };
			function set(a, ...r) { a = r.length; return a + JSON.stringify(r[0]) }
			for (let i = 0; i < 3000; i++) { const r = [len(), len(i, {}), at(i % 4, i, {}, "x"), at(-1, 1), at("length", 1), sum(i, 0.5, 2), sum(), set({}, [i])]; if (i > 2990) out.push(JSON.stringify(r)) }
			Array.prototype[2] = "proto"; for (let i = 0; i < 5; i++) out.push(at(i, "a")); delete Array.prototype[2]`,
			"proto"},
		"the array": {`
			const keep = (...r) => r, both = (a, ...r) => { r.push(a); return r.length + JSON.stringify(r) }, cap = (...r) => () => r;
			for (let i = 0; i < 3000; i++) { const a = keep(i, { i }), b = keep(i, { i }); if (a === b || !Array.isArray(a)) out.push("same"); if (i > 2990) out.push(JSON.stringify([a, keep(), cap(i)()]), both(i), both(i, 1, "x")) }`,
			"[[2999,{"},
		"spread in calls": {`
			const show = (a, b, c) => JSON.stringify([a, b, c]), f = (...r) => show(...r), g = (...r) => show(0, ...r), call = (h, ...r) => h(...r);
			const o = { k: 5, m(...r) { return this.k + show(...r) }, n(...r) { return this.m(...r) } };
			class Base { constructor(a, b) { this.a = a; this.b = b } } class Top extends Base { constructor(...r) { super(...r); this.n = r.length } } const make = (K, ...r) => new K(...r);
			for (let i = 0; i < 3000; i++) { const r = [f(), f(i), f(i, {}, "x", 4), g(i, [i]), o.n(i), call(Math.max, 1, i), call(show, i), make(Top, i, {}, 3), make(Base)]; if (i > 2990) out.push(JSON.stringify(r)) }`,
			"2999"},
		"element in a parameter": {`
			const V = [1, "s", 2.5, { a: 1 }, [2], undefined, null, true];
			function f(a, ...r) { a = r[0]; for (let i = 0; i < r.length; i++); return a } function g(a, k, ...r) { a = r[k]; return a }
			for (let i = 0; i < 3000; i++) { const r = [f({}, V[i % 8]), g([i], i % 3, V[i * 3 % 8], i)]; if (i > 2980) out.push(JSON.stringify(r)) }`,
			"[2.5,"},
		"errors": {`
			const fail = (a) => { if (a % 7 === 3) throw new RangeError("a" + a); return a }, f = (...r) => fail(...r), none = (...r) => r[0](...r);
			for (let i = 0; i < 3000; i++) { try { f(i) } catch (e) { if (i > 2900) out.push(e.message + e.stack) } try { none(i) } catch (e) { if (i > 2990) out.push(e.message + e.stack) } }`,
			"not a function"},
		"another iterator": {`
			const show = (a, b) => a + "," + b, f = (...r) => show(...r), P = Array.prototype, old = P[Symbol.iterator], it = Object.getPrototypeOf([][Symbol.iterator]()), next = it.next;
			for (let i = 0; i < 5000; i++) {
				if (i === 2000) P[Symbol.iterator] = function* () { for (let k = this.length; k-- > 0;) yield this[k] };
				if (i === 3000) P[Symbol.iterator] = old;
				if (i === 4000) it.next = function () { const r = next.call(this); r.value += 10; return r };
				const r = f(1, 2); if (out[out.length - 1] !== r) out[out.length] = r;
			}
			it.next = next`,
			"1,2\n2,1\n1,2\n11,12"},
	})
}

// A spread in a call, an object or an array gives the same in hot code, for every kind of value.
func TestJITSpread(t *testing.T) {
	sameWithoutJIT(t, map[string]jitScript{
		"calls": {`
			const show = (a, b, c) => JSON.stringify([a, b, c]), o = { k: 2, m(...r) { return this.k + show(...r) } }; function count() { return arguments.length }
			class Base { constructor(a, b) { this.a = a; this.b = b } } class Top extends Base { constructor(r) { super(...r) } } const make = (K, r) => new K(...r);
			const V = [[], [1], ["s", { q: 1 }], [1, 2, 3, 4, 5], [, 1], "str", new Set([1, 2]), 5, null, Array.from({ length: 40 }, (_, i) => i)];
			for (let i = 0; i < 3000; i++) { const v = V[i % 10], r = []; for (const f of [() => show(...v), () => show(i, ...v), () => o.m({ i }, 1, ...v), () => count(...v), () => Math.max(...v), () => make(Base, v), () => make(Top, [v]), () => show(...[{ i }]), () => o.no(...v)]) try { r.push(f()) } catch (e) { r.push(e.message + e.stack) } if (i > 2950) out.push(JSON.stringify(r)) }`,
			"not a function"},
		"objects": {`
			const V = [{ id: 1, name: "Alice" }, {}, null, undefined, "ab", [1, 2], { get g() { return 7 } }, { 1: 1, b: 2, 0: 0 }, Object.freeze({ id: 2 }), Object.fromEntries(Array.from({ length: 20 }, (_, i) => ["k" + i, i]))];
			for (let i = 0; i < 3000; i++) { const v = V[i % 10], w = V[i * 3 % 10]; const r = [{ ...v }, { ...v, x: i }, { x: [i], ...v, y: i % 2 ? "odd" : { i } }, { ...v, ...w }, { ...v, id: { i }, name: "Bob" }]; r[1].more = 1; r[1].last = [i]; if (i > 2970) out.push(JSON.stringify(r)) }`,
			`{"id":{"i":2980},"name":"Bob"}`},
		"arrays": {`
			const V = [[], [1, { a: 1 }], [, 2], "ab", new Set([3]), Array.from({ length: 30 }, (_, i) => i)];
			for (let i = 0; i < 3000; i++) { const v = V[i % 6], w = V[i * 5 % 6]; const r = [[...v], [...v, i], [i, ...v, ...w, { i }]]; r[0].push(1); if (i > 2980) out.push(JSON.stringify(r)) }`,
			"[null,2,1]"},
		"keys of functions": {`
			class C { m() { } } for (let i = 0; i < 3000; i++) { const f = [function () { }, () => 1, [1], new C().m, { a: 1 }][i % 5]; f.w = { i }; f.x = [i]; f.y = 1; f.z = 2; if (i > 2990) out.push(JSON.stringify({ ...f })) }`,
			`"w":{"i":2999}`},
	})
}

// Constructors, super and functions with rest arguments are a part of the code of a function that runs often.
func TestJITPartsOfCallers(t *testing.T) {
	sameWithoutJIT(t, map[string]jitScript{
		"classes": {`
			let bad = 0; class A { constructor(a, b) { if (a === bad) throw new Error("no " + a); this.a = a; this.b = b } sum() { return this.a + this.b } }
			class B extends A { constructor(a, b) { super(a, b); this.c = [a]; this.t = new.target.name } sum() { return super.sum() + this.c[0] } }
			class C extends B { } class D extends A { constructor(a) { if (a % 2) super(a, 1); else return { a, b: 0 } } }
			function run(n, K) { let s = 0; for (let i = 1; i < n; i++) { const o = new K(i, i % 9 ? 2 : "x"); s = (s * 31 + o.a + (o.sum ? String(o.sum()).length : 1)) | 0 } return s }
			for (const K of [A, B, C, D]) { out.push(run(50000, K)); bad = 777; try { run(50000, K); out.push("none") } catch (e) { out.push(e.message + e.stack) } bad = 0 }
			A.prototype.sum = function () { return "changed" }; out.push(run(50000, C)); Object.setPrototypeOf(B, class { constructor() { this.a = 5 } }); out.push(run(50000, C), new C(1, 2).t)`,
			"no 777"},
		"rest": {`
			const last = (...r) => r[r.length - 1], pass = (...r) => last(...r), two = (a, b, ...r) => a + b + r.length, keep = (...r) => r, app = function () { return two.apply(null, arguments) };
			function all(...r) { let s = ""; for (let i = 0; i <= r.length; i++) s += r[i]; return s }
			function run(n, v) { let s = 0; for (let i = 0; i < n; i++) { const x = i % 50 ? i : { i }; s = (s * 31 + String(pass(1, x)).length + pass(...v, i) + two(...v) + two(i, 1, x, x) + all(x, i, 1.5).length + keep(x, ...v).length + app(i, 2, x)) | 0 } return s }
			out.push(run(40000, [1, 2])); out.push(run(40000, [1, 2, 3, { a: 1 }])); out.push(run(300, [])); out.push(run(300, new Set([4, 5, 6])))
			const it = Array.prototype[Symbol.iterator]; Array.prototype[Symbol.iterator] = function* () { yield 1; yield 2; yield 3 }; out.push(run(300, [7]), all(...[9])); Array.prototype[Symbol.iterator] = it; out.push(run(300, [7]), all(...[9]))`,
			"9undefined"},
	})
}

// The parts of a template or of a chain of + go into one string, in the order that scripts see.
func TestJITStringParts(t *testing.T) {
	sameWithoutJIT(t, map[string]jitScript{
		"parts": {`
			const names = ["Alice", "Bob", "", "\u0416", "x".repeat(40), "y".repeat(600), "z".repeat(9000)], nums = [0, 9, -10, 99, 1000, 99999, 2147483647, -2147483648, 1.5, NaN, true, null, undefined, 12n];
			for (let i = 0; i < 3000; i++) { const u = names[i % 7], v = nums[i % 14]; const r = "<a id=\"" + i + "\">" + u + " " + v + "</a>" + i, q = u + ":" + v + u + -i, k = i % 9 + "-" + i; if (i > 2980) out.push(r, q, k) }
			for (let i = 0; i < 3000; i++) { const s = "s" + i, a = s + 1, b = s + 2 + a; let c = s; c += "x"; c += i; if (i > 2990) out.push(s, a, b, c) }`,
			`<a id="2982">Alice 0</a>2982`},
		"order": {`
			let seen = ""; const o = (k) => ({ toString() { seen += "s" + k; return "<" + k + ">" }, valueOf() { seen += "v" + k; return k } });
			for (let i = 0; i < 2000; i++) { seen = ""; const r = "a" + o(1) + (seen += "-") + o(2) + i; let e = ""; try { e = "b" + i + Symbol("x") + o(3) } catch (x) { e = x.name + x.message } if (i > 1990) out.push(r, seen, e) }`,
			"v1-v2"},
	})
}

type jitScript struct{ code, want string }

// sameWithoutJIT runs the scripts with and without the JIT. What they put in out must be the same, and have want in it.
func sameWithoutJIT(t *testing.T, scripts map[string]jitScript) {
	t.Helper()

	eval := func(t *testing.T, rt *qjs.Runtime, code string) string {
		t.Helper()
		return evalText(t, rt, "{ const out = []; "+code+"; out.join('\\n') }")
	}

	off := newTestRuntime(t, qjs.Option{DisableJIT: true})
	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		for name, script := range scripts {
			t.Run(name, func(t *testing.T) {
				want := eval(t, off, script.code)
				require.Contains(t, want, script.want)

				for range 2 {
					assert.Equal(t, want, eval(t, rt, script.code))
				}
			})
		}
	})
}

// Objects that are only reachable through each other are freed without deep recursion.
func TestJITFreeDeepObjects(t *testing.T) {
	const code = `{
		function Node(left, right) { this.left = left; this.right = right }
		let n = 0;
		for (let k = 0; k < 2; k++) {
			let a = new Node(null, null), b = { left: null, right: null }, c = [1];
			for (let i = 0; i < 200000; i++) { a = new Node(a, new Node(1, 2)); b = { left: b, right: [i] }; c = [c, { c: [i] }]; n++ }
			a = b = c = null;
		}
		n
	}`

	// The limit also is the size of the region on processors with 32 bits.
	withAndWithoutJIT(t, qjs.Option{MemoryLimit: 256 << 20}, func(t *testing.T, rt *qjs.Runtime) {
		assert.Equal(t, "400000", evalText(t, rt, code))
	})
}

func TestJITStackOverflow(t *testing.T) {
	const code = `{
		let depth = 0, found = [];
		function f(n) { depth++; return f(n + 1) + 1 }
		for (let i = 0; i < 20; i++) { depth = 0; try { f(0) } catch (e) { found.push(e.name + (depth > 100)) } }
		[...new Set(found)].join()
	}`

	const small = `{
		let n = 0, last;
		function f() { n++; if (n > 1e7) return 1; return f() }
		for (let i = 0; i < 5; i++) { n = 0; try { f() } catch (e) { last = e.name + (n > 100) } }
		last
	}`

	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		assert.Equal(t, "RangeErrortrue", evalText(t, rt, code))
		assert.Equal(t, "RangeErrortrue", evalText(t, rt, small))
	})
}

// A call that is compiled into its caller more than once, for values of other types, checks the room
// on the stack each time.
func TestJITStackOverflowInPartsOfCallers(t *testing.T) {
	scripts := map[string]string{
		"known value": `
			function outer() { if (400) inner() }
			function inner() {
				switch (typeof v) {
				case "number": Object.is ? "-0" : String;
				case "bigint": +"n";
				case "symbol": return "sym";
				case "function": return "fn";
				case "object": if (v) return "null"; t += ++inner + ","; t + "}" (v.length | 0);
				}
				String;
			}
			function endless() { outer(); endless() }`,
		"many types": `
			let n = 0;
			const same = (x) => x, twice = (x) => same(x) === 3 ? same(1) : same(2);
			function endless(x) {
				n++;
				twice(typeof x == "string" ? x.length : x);
				return endless(n % 3 ? "s" : n % 2 ? 1.5 : 7) + 1;
			}`,
	}

	for name, script := range scripts {
		t.Run(name, func(t *testing.T) {
			withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
				assert.Equal(t, "120", evalText(t, rt, script+`
					let caught = 0;
					for (let i = 0; i < 120; i++) {
						try { endless(i) } catch (e) { caught += e instanceof RangeError }
					}
					caught`))
			})
		})
	}
}

func TestJITStackTrace(t *testing.T) {
	const code = `{
		function inner(i) {
			if (i === 4999) null.x;
			return i;
		}
		function outer(i) {
			return inner(i) + 1;
		}
		let trace;
		try {
			for (let i = 0; i < 5000; i++) outer(i);
		} catch (e) { trace = e.stack }
		trace.trim().split("\n").map(line => line.trim()).join("|");
	}`

	want := evalText(t, newTestRuntime(t, qjs.Option{DisableJIT: true}), code)
	require.Contains(t, want, "inner")
	require.Contains(t, want, "outer")
	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		assert.Equal(t, want, evalText(t, rt, code))
	})
}

// Machine code writes the headers of its frames only when something looks at them, as an Error does that a function
// called by a built-in one makes. All frames are there then, also those below other built-in functions.
func TestJITStackTraceThroughBuiltins(t *testing.T) {
	sameWithoutJIT(t, map[string]jitScript{
		"callbacks": {`
			const trace = (i) => new Error("x" + i).stack;
			const leaf = (list, i) => list.map((v) => v === i % 7 ? trace(i) : v).join();
			const middle = (list, i) => leaf(list, i) + [i].filter((v) => v % 2).length;
			const outer = (i) => middle([1, 2, 3, 4, 5, 6, 7], i);
			const nested = (n, i) => n ? [n].reduce((text, v) => text + nested(v - 1, i), "") : i % 60 ? n : trace(i);
			const replaced = (i) => "abab".replace(/b/g, () => i % 40 ? "c" : trace(i));
			const applied = (i) => Array.prototype.map.call([i], (v) => v % 30 ? v : trace(v))[0] + Math.max.apply(null, [i, 3]);
			for (let i = 0; i < 4000; i++) { const text = outer(i) + nested(4, i) + replaced(i) + applied(i); if (i % 420 < 2) out.push(text) }`, "at outer"},
		"errors of built-in functions": {`
			const caught = (f, i) => { try { return String(f(i)) } catch (e) { return e.name + e.message + e.stack } };
			const sorted = (i) => [3, 1, 2].sort((a, b) => { if (i % 50 === 0) throw new TypeError("sort"); return a - b });
			const frozen = (i) => i % 50 ? i : Object.defineProperty(Object.freeze({ i }), "z", { value: i });
			const repeated = (i) => "abc".repeat(i % 50 ? i % 5 : -1);
			const made = (i) => new Array(i % 50 ? 3 : -1).length;
			const json = (i) => JSON.stringify([{ toJSON() { if (i % 50 === 0) throw new Error("json"); return i } }]);
			const all = (i) => caught(sorted, i) + caught(frozen, i) + caught(repeated, i) + caught(made, i) + caught(json, i);
			for (let i = 0; i < 4000; i++) { const text = all(i); if (i % 450 === 0) out.push(text) }`, "at repeat"},
	})
}

// Running out of memory is an exception in hot code too, and the runtime can go on.
func TestJITOutOfMemory(t *testing.T) {
	for name, code := range map[string]string{
		"new":     "function P(a) { this.a = a; this.b = 1 } const all = []; for (;;) all.push(new P(1))",
		"grow":    "const all = []; for (;;) { const o = {}; o.a = 1; o.b = 2; o.c = 3; o.d = 4; o.e = 5; o.f = 6; all.push(o) }",
		"linked":  "function L(next) { this.next = next } let list = null; for (;;) list = new L(list)",
		"strings": "const all = []; for (let i = 0; ; i++) all.push('text' + i)",
		"literal": "let list = null; for (;;) list = { list, a: [1, 2] }",
	} {
		t.Run(name, func(t *testing.T) {
			withAndWithoutJIT(t, qjs.Option{MemoryLimit: 24 << 20}, func(t *testing.T, rt *qjs.Runtime) {
				for range 3 {
					_, err := rt.Eval("test.js", qjs.Code("{"+code+"}"))
					// It is null when there is no memory for the error.
					require.Regexp(t, "out of memory|null", extractErr(0, err))
					require.NotErrorIs(t, err, qjs.ErrRuntimeUnusable)
				}

				assert.Equal(t, "499500", evalText(t, rt, "{ let s = 0; for (let i = 0; i < 1000; i++) s += i; s }"))
			})
		})
	}
}

// uniqueFunctions is a script with hot functions that no other script has.
func uniqueFunctions(id, count int) string {
	code := "{ let total = 0;"
	for i := range count {
		code += fmt.Sprintf(`
			function f%[1]d(o, n) { let s = %[1]d; for (let i = 0; i < n; i++) { s += o.a * i + o.b; o.c = s %% 7; if (s > 1e6) s -= 1e6; o.d = [i, o.c] } return s + o.d[1] }
			total += f%[1]d({ a: 1, b: 2, c: 3, d: null }, 700) * 0 + 1;`, id*count+i)
	}

	return code + "total }"
}

// The memory for machine code is used again when it is full.
func TestJITCodeIsFull(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	rt.LimitCode(2 << 20)
	before := rt.CodeSize()

	for i := range 150 {
		require.Equal(t, "20", evalText(t, rt, uniqueFunctions(i, 20)))
	}

	if hasJIT {
		assert.Equal(t, 2<<20, rt.CodeSize()-before)
	}
}

// When the memory for code is full, machine code goes on in the interpreter where it comes to a case
// that has no code yet. Each value must have the right number of references there: the big arrays
// would not fit in the memory if they stayed. The memory for code is not free again before the end,
// as the loop that calls main is machine code.
func TestJITCodeIsFullReleasesValues(t *testing.T) {
	cases := map[string]string{
		"argument of a call": `const first = (a) => a.length, second = (a) => a.length + 1, call = (a, f) => { f(a) };
			run = (late) => call(big(), late ? second : first);`,
		"object of a method": `const first = () => 1, second = () => 2, call = (o) => { o.m(1) };
			run = (late) => { const o = big(); o.m = late ? second : first; call(o) };`,
	}

	for name, script := range cases {
		t.Run(name, func(t *testing.T) {
			rt := newTestRuntime(t, qjs.Option{MemoryLimit: 64 << 20})
			rt.LimitCode(1 << 20)
			assert.Equal(t, "done", evalText(t, rt, `(() => {
				let run, result;
				const big = () => new Array(20000).fill(1.5);
				`+script+`
				const main = () => {
					for (let i = 0; i < 2000; i++) run(false);
					`+uniqueFunctions(1, 600)+`
					for (let i = 0; i < 2000; i++) run(i % 2 === 0);
					result = "done";
				};
				for (let i = 0; i < 3000; i++) "a".replace("a", i < 2999 ? () => "" : main);
				return result;
			})()`))
		})
	}
}

// The compiler keeps functions and objects alive, but not for ever.
func TestJITKeepsNoGarbage(t *testing.T) {
	withAndWithoutJIT(t, qjs.Option{MemoryLimit: 64 << 20}, func(t *testing.T, rt *qjs.Runtime) {
		for i := range 300 {
			require.Equal(t, "1048576", evalText(t, rt, fmt.Sprintf(`{
				const big = new Uint8Array(1 << 20), add%[1]d = (i) => big[i & 1023] + big.length;
				let last; for (let i = 0; i < 1000; i++) last = add%[1]d(i); last }`, i)))
		}
	})
}

// The functions stay, and what their machine code knew of the objects they were called with does not keep those.
func TestJITLetsGoOfObjects(t *testing.T) {
	for name, limit := range map[string]int{"no limit": 0, "limit": 64 << 20} {
		t.Run(name, func(t *testing.T) {
			withAndWithoutJIT(t, qjs.Option{MemoryLimit: limit}, func(t *testing.T, rt *qjs.Runtime) {
				evalText(t, rt, `
					var plugin, refs = [];
					function make(i) {
						class Base { constructor() { this.big = Base.big } get size() { return this.big.length } }
						Base.big = new Uint8Array(1 << 20);
						class Plugin extends Base { step(n) { return n + i + super.size } }
						return new Plugin();
					}
					function use() {
						let s = 0;
						for (let i = 0; i < 300; i++) s += plugin.step(i) + plugin.size;
						return s;
					}`)

				for i := range 300 {
					result := evalText(t, rt, fmt.Sprintf("plugin = make(%d); refs.push(new WeakRef(plugin)); use()", i))
					require.Equal(t, strconv.Itoa(44850+300*i+(600<<20)), result)
				}

				// a job ends at each await
				evalText(t, rt, `
					(async () => {
						for (let i = 0; i < 300; i++) {
							plugin = make(i);
							refs.push(new WeakRef(plugin));
							use();
							await null;
						}
					})(); 0`)

				alive, err := strconv.Atoi(evalText(t, rt, "refs.filter((r) => r.deref()).length"))
				require.NoError(t, err)
				assert.Less(t, alive, 300)
			})
		})
	}
}

func TestJITStopsScripts(t *testing.T) {
	for name, code := range map[string]string{
		"loop":      "let s = 0; for (;;) s = (s + 1) | 0",
		"calls":     "function f(n) { return n ? f(n - 1) + 1 : 0 } for (;;) f(20)",
		"objects":   "function P(a) { this.a = a } let p = new P(0); for (;;) p = new P(p.a + 1)",
		"catch":     "for (;;) { try { for (;;) null.x } catch {} }",
		"go":        "for (;;) echo(1)",
		"callbacks": "const a = [1, 2, 3]; for (;;) a.forEach((x) => x + 1)",
	} {
		t.Run(name, func(t *testing.T) {
			withAndWithoutJIT(t, qjs.Option{MaxExecutionTime: 30}, func(t *testing.T, rt *qjs.Runtime) {
				rt.Context().SetFunc("echo", func(this *qjs.This) (*qjs.Value, error) {
					return this.Context().NewInt32(this.Args()[0].Int32()), nil
				})

				for range 2 {
					start := time.Now()
					_, err := rt.Eval("test.js", qjs.Code("{"+code+"}"))
					require.ErrorContains(t, err, "interrupted")
					assert.Less(t, time.Since(start), 5*time.Second)
				}

				assert.Equal(t, "3", evalText(t, rt, "1 + 2"))
			})

			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()

			rt := newTestRuntime(t, qjs.Option{Context: ctx, CloseOnContextDone: true})
			rt.Context().SetFunc("echo", func(this *qjs.This) (*qjs.Value, error) { return this.Args()[0].Clone(), nil })
			time.AfterFunc(30*time.Millisecond, cancel)

			_, err := rt.Eval("test.js", qjs.Code("{"+code+"}"))
			require.ErrorIs(t, err, context.Canceled)
		})
	}
}

// Machine code calls Go, which runs other machine code of the same runtime on the same stack.
func TestJITAndGoCallEachOther(t *testing.T) {
	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		failure := errors.New("no")

		rt.Context().SetFunc("nested", func(this *qjs.This) (*qjs.Value, error) {
			n := this.Args()[0].Int32()
			if n%100 == 99 {
				return nil, failure
			}

			growStack(int(n % 50))

			return this.Context().Eval("nested.js", qjs.Code(
				fmt.Sprintf("{ let s = 0; for (let i = 0; i < 400; i++) s += i; s + (%d > 1990 ? work(3) : 0) }", n)))
		})

		assert.Equal(t, "159982028,20", evalText(t, rt, `
			function work(n) {
				let s = 0, failed = 0;
				for (let i = 0; i < n; i++) try { s += nested(i) + i } catch (e) { if (e.message.includes("no")) failed++; }
				return n === 3 ? s * 0 + 1 : [s, failed].join();
			}
			work(2000)`))
	})
}

// A Go function that panics or closes the runtime ends hot code as it ends other code.
func TestJITAndGoFunctionsThatEndIt(t *testing.T) {
	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		rt.Context().SetFunc("end", func(this *qjs.This) (*qjs.Value, error) {
			switch this.Args()[0].Int32() {
			case 4000:
				panic("the end")
			case 8000:
				rt.Close()
			}

			return this.Context().NewInt32(1), nil
		})

		const code = "{ const call = (i) => end(i) + 1; let s = 0; for (let i = %d; i < 9000; i++) s += call(i); s }"

		_, err := rt.Eval("test.js", qjs.Code(fmt.Sprintf(code, 0)))
		require.ErrorContains(t, err, "the end")
		assert.Equal(t, "3", evalText(t, rt, "1 + 2"))

		_, err = rt.Eval("test.js", qjs.Code(fmt.Sprintf(code, 4001)))
		require.ErrorIs(t, err, qjs.ErrRuntimeClosed)
	})
}

func TestMemoryForCode(t *testing.T) {
	if !hasJIT {
		t.Skip("there is no JIT")
	}

	const space = 64 << 20

	rt := newTestRuntime(t, qjs.Option{})
	assert.Zero(t, rt.GrowCode(0))
	assert.Zero(t, rt.GrowCode(space+1))
	assert.Zero(t, rt.GrowCode(1<<63))

	first := rt.GrowCode(1)
	require.NotZero(t, first)
	assert.Equal(t, first+(64<<10), rt.GrowCode(1<<20), "parts have a whole number of pages")
	assert.Zero(t, rt.GrowCode(space-(1<<20)), "not enough is left")
	assert.NotZero(t, rt.GrowCode(space-(1<<20)-(64<<10)))
	assert.Zero(t, rt.GrowCode(1))

	off := newTestRuntime(t, qjs.Option{DisableJIT: true})
	assert.Zero(t, off.GrowCode(1))
}

func TestJITOnManyThreads(t *testing.T) {
	var group sync.WaitGroup

	for i := range 4 * runtime.GOMAXPROCS(0) {
		group.Add(1)

		go func() {
			defer group.Done()

			rt := must(qjs.New(qjs.Option{DisableJIT: i%4 == 0}))
			defer rt.Close()

			for j := range 5 {
				value, err := rt.Eval("test.js", qjs.Code(fmt.Sprintf(`{
					function P(a) { this.a = a; this.b = %[1]d; this.c = this.a + this.b; this.d = 1 }
					let s = 0; for (let i = 0; i < 5000; i++) s += new P(i).c; s }`, i+j)))
				if assert.NoError(t, err) {
					assert.Equal(t, int32(12497500+5000*(i+j)), value.Int32())
					value.Free()
				}
			}
		}()
	}

	group.Wait()
}

// The compiler makes no object when only the code of one function sees it, until something else gets it.
func TestJITObjectsThatDoNotEscape(t *testing.T) {
	const classes = `class V {
			constructor(x, y) { this.x = x; this.y = y }
			add(o) { return new V(this.x + o.x, this.y + o.y) }
			same(o) { return this === o }
			get sum() { return this.x + this.y }
		}
		const kept = [];`

	for name, test := range map[string]struct{ code, want string }{
		"numbers": {`(n) => { let p = new V(0.5, 1); for (let i = 0; i < 5; i++) p = p.add(new V(i, n)); return p.sum }`, "10006.5"},
		"identity": {`(n) => { const p = new V(n, 1), q = p, r = new V(n, 1);
			return [p === q, p === r, p.same(q), p != r, p == null, p instanceof V, p instanceof Map, typeof p].join() }`,
			"true,false,true,true,false,true,false,object"},
		"strings in fields":         {`(n) => { const o = { a: "a" + n, b: "b" + n }, t = o.a; o.a = o.b; o.b = t; return o.a + o.b }`, "b1999a1999"},
		"object in an object":       {`(n) => { const o = { a: { b: { c: "c" + n } } }, t = o.a; o.a = { b: t.b, d: t }; return o.a.d.b.c + (o.a.d === t) }`, "c1999true"},
		"an object that has itself": {`(n) => { const o = { v: n }; o.me = o; return o.me.me.v }`, "1999"},
		"one way keeps it":          {`(n) => { const o = { a: "a" + n }; if (n % 100 === 99) kept.push(o); o.a += "!"; return kept.at(-1)?.a + o.a }`, "a1999!a1999!"},
		"an exception": {`(n) => { const o = { a: "a" + n, b: null }; try { if (n % 3 === 1) o.b.c; o.b = 1 } catch (e) { o.c = e.name } return JSON.stringify(o) }`,
			`{"a":"a1999","b":null,"c":"TypeError"}`},
		"a field is the result": {`(n) => { const f = (a) => { const o = { v: { w: a + "x" } }; return o.v }; return f(n).w }`, "1999x"},
		"arrays":                {`(n) => { let [a, b] = [n, "b"]; [a, b] = [b, a]; const t = [a, b]; t[0] += 1; return t[0] + t.length + b }`, "b121999"},
		"closures":              {`(n) => { let s = 0; const add = (a) => (b) => { s += a; return a + b }; return add(n)(1) + s }`, "3999"},
		"one way keeps a closure": {`(n) => { let c = n; const up = () => ++c; up(); if (n % 100 === 99) kept.push(up); up(); return c + "," + kept.at(-1)?.() + "," + c }`,
			"2001,2002,2002"},
		"a closure writes what has it": {`(n) => { let o = { v: n }; o.f = () => { o = { v: o.v + 1, f: o.f }; return o.v }; o.f(); return o.f() + o.v }`, "4002"},
		"another kind later":           {`(n) => { let o = { v: n }; if (n > 1000) o = { w: "w" + n, v: 1 }; else if (n > 500) o.w = 0.5; return o.v + "," + o.w }`, "1,w1999"},
	} {
		t.Run(name, func(t *testing.T) {
			withAndWithoutJIT(t, qjs.Option{MemoryLimit: 64 << 20}, func(t *testing.T, rt *qjs.Runtime) {
				assert.Equal(t, test.want, evalText(t, rt, `(() => { `+classes+`
					const f = `+test.code+`;
					let last; for (let i = 0; i < 2000; i++) last = f(i); return String(last) })()`))
			})
		})
	}

	// A change of the class is seen at once.
	withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
		assert.Equal(t, "3,7,set 1", evalText(t, rt, `(() => { `+classes+`
			let log = "";
			const f = (a) => new V(a, 2).sum, run = () => { let last; for (let i = 0; i < 2000; i++) last = f(1); return last };
			const before = run();
			Object.defineProperty(V.prototype, "sum", { get() { return 7 } });
			const after = run();
			Object.defineProperty(V.prototype, "x", { set(v) { log = "set " + v }, get() { return 0 } });
			run();
			return [before, after, log].join() })()`))
	})
}

// Machine code relies on the keys of prototypes, so it must see each change of one, also of a prototype that
// nothing relied on before.
func TestJITSeesChangesOfPrototypes(t *testing.T) {
	for name, test := range map[string]struct{ code, change, want string }{
		"a new key near":    {`const P = {}, M = Object.create(P), o = Object.create(M); f = () => o.x`, `M.x = 1`, ",1"},
		"a new key far":     {`const P = {}, M = Object.create(P), o = Object.create(M); f = () => o.x`, `P.x = 1`, ",1"},
		"a number as a key": {`const P = {}, o = Object.create(P); f = () => o[7]`, `P[7] = 1`, ",1"},
		"another prototype": {`const P = { x: 1 }, o = { __proto__: P, g() { return super.x } }; f = () => o.g()`, `Object.setPrototypeOf(o, { x: 2 })`, "1,2"},
		"a read-only key":   {`const P = {}, M = Object.create(P); f = () => { const o = Object.create(M); try { o.x = 1 } catch { return "error" } return o.x }`, `Object.defineProperty(P, "x", { value: 0 })`, "1,error"},
		"a setter":          {`class A { constructor() { this.x = 1 } } f = () => Object.keys(new A()).length`, `Object.defineProperty(A.prototype, "x", { set() {} })`, "1,0"},
		"a key deleted":     {`class A { g() { return 1 } } class B extends A { g() { return 2 } } const o = new B(); f = () => o.g()`, `delete B.prototype.g`, "2,1"},
		"a static method":   {`class A { static g() { return 1 } } class B extends A {} f = () => B.g()`, `B.g = () => 2`, "1,2"},
		"the super class":   {`class A { constructor() { this.x = 1 } } class B extends A {} f = () => new B().x`, `Object.setPrototypeOf(B, class { constructor() { this.x = 2 } })`, "1,2"},
		"instanceof":        {`class A {} class B extends A {} class C {} const o = new B(); f = () => o instanceof C`, `Object.setPrototypeOf(B.prototype, C.prototype)`, "false,true"},
		"the size of a Map": {`class A extends Map {} const o = new A([[1, 2]]); f = () => o.size`, `Object.defineProperty(A.prototype, "size", { value: 5 })`, "1,5"},
		"a for in loop":     {`const P = {}, o = Object.create(P); o.a = 1; f = () => { let s = ""; for (const k in o) s += k; return s }`, `P.b = 1`, "a,ab"},
		"a key of strings":  {`f = () => "abc".x`, `String.prototype.x = 1`, ",1"},
		"the iterator of arrays": {`f = () => { const [a] = [1, 2]; return a }`,
			`Object.getPrototypeOf([][Symbol.iterator]()).next = () => ({ done: false, value: 3 })`, "1,3"},
	} {
		t.Run(name, func(t *testing.T) {
			withAndWithoutJIT(t, qjs.Option{}, func(t *testing.T, rt *qjs.Runtime) {
				assert.Equal(t, test.want, evalText(t, rt, `(() => { let f; `+test.code+`;
					const run = () => { let last; for (let i = 0; i < 3000; i++) last = f(); return last };
					const before = run(); `+test.change+`; return [before, run()].join() })()`))
			})
		})
	}
}
