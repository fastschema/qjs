package qjs_test

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"testing/fstest"
	"time"

	"github.com/fastschema/qjs"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func TestFiles(t *testing.T) {
	outside := t.TempDir()
	dir := filepath.Join(outside, "root")
	require.NoError(t, os.Mkdir(dir, 0o700))
	require.NoError(t, os.WriteFile(filepath.Join(outside, "secret.txt"), []byte("secret"), 0o600))

	rt := newTestRuntime(t, qjs.Option{CWD: dir})

	t.Run("write and read", func(t *testing.T) {
		assert.Equal(t, "line 1|line 2|null|true|7|line 2", evalText(t, rt, `{
			let f = std.open("a.txt", "w");
			f.puts("line 1\n"); f.printf("line %d\n", 2); f.close();
			f = std.open("a.txt", "r");
			const seen = [f.getline(), f.getline(), f.getline(), f.eof()];
			f.seek(7, std.SEEK_SET);
			seen.push(f.tell(), f.getline());
			f.close();
			seen.map(String).join("|")
		}`))
		assert.Equal(t, "line 1\nline 2\n", fileContent(filepath.Join(dir, "a.txt")))

		assert.Equal(t, "line 1\nline 2\nmore", evalText(t, rt, `{
			const f = std.open("/a.txt", "a+"); f.puts("more"); f.close(); std.loadFile("a.txt")
		}`))
	})

	t.Run("large files", func(t *testing.T) {
		data := strings.Repeat("0123456789", 100_000)
		require.NoError(t, os.WriteFile(filepath.Join(dir, "large.txt"), []byte(data), 0o600))
		assert.Equal(t, "1000000 9 true", evalText(t, rt, `{
			const text = std.loadFile("large.txt");
			const f = std.open("copy.txt", "w");
			for (let i = 0; i < text.length; i += 333) f.puts(text.slice(i, i + 333));
			f.close();
			[text.length, text.at(-1), std.loadFile("copy.txt") === text].join(" ")
		}`))
	})

	t.Run("directories", func(t *testing.T) {
		assert.Equal(t, "0|., .., b.txt|0 5 true false|false true|0|0|0", evalText(t, rt, `{
			const seen = [os.mkdir("sub")];
			const f = std.open("sub/a.txt", "w"); f.puts("hello"); f.close();
			os.rename("sub/a.txt", "sub/b.txt");
			seen.push(os.readdir("sub")[0].sort().join(", "));
			const type = (mode, kind) => (mode & os.S_IFMT) === kind;
			const [file, error] = os.stat("sub/b.txt"), [sub] = os.stat("sub");
			seen.push([error, file.size, type(file.mode, os.S_IFREG), type(file.mode, os.S_IFDIR)].join(" "));
			seen.push([type(sub.mode, os.S_IFREG), type(sub.mode, os.S_IFDIR)].join(" "));
			seen.push(os.utimes("sub/b.txt", 1000, 2000), os.remove("sub/b.txt"), os.remove("sub"));
			seen.join("|")
		}`))
		assert.NoDirExists(t, filepath.Join(dir, "sub"))
	})

	t.Run("time", func(t *testing.T) {
		assert.Equal(t, "0 1700000000123", evalText(t, rt, `
			[os.utimes("a.txt", 1, 1700000000123), os.stat("a.txt")[0].mtime].join(" ")`))

		info, err := os.Stat(filepath.Join(dir, "a.txt"))
		require.NoError(t, err)
		assert.Equal(t, time.UnixMilli(1700000000123).UTC(), info.ModTime().UTC())
	})

	// The numbers are the same on all platforms.
	t.Run("errors", func(t *testing.T) {
		for code, number := range map[string]int{
			`os.open("missing.txt", os.O_RDONLY)`:                           -2,
			`os.stat("missing.txt")[1]`:                                     2,
			`os.stat("")[1]`:                                                2,
			`os.readdir("missing")[1]`:                                      2,
			`os.remove("missing.txt")`:                                      -2,
			`os.rename("missing.txt", "b.txt")`:                             -2,
			`os.open("a.txt", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)`: -17,
			`os.close(50)`:                                                  -9,
			`os.open("/", os.O_WRONLY)`:                                     -21,
			`os.remove("/")`:                                                -16,
			`(os.mkdir("d"), os.mkdir("d"))`:                                -17,
			`os.readdir("a.txt")[1]`:                                        20,
			`os.read(50, new ArrayBuffer(1), 0, 1)`:                         -9,
		} {
			assert.Equal(t, fmt.Sprint(number), evalText(t, rt, code), code)
		}

		assert.Equal(t, "2 No such file or directory", evalText(t, rt, `{
			const error = {}; std.open("missing.txt", "r", error); error.errno + " " + std.strerror(error.errno)
		}`))
	})

	t.Run("stay in the root", func(t *testing.T) {
		assert.Equal(t, "null 2 -2 -2 -2", evalText(t, rt, `[
			String(std.loadFile("../secret.txt")), os.stat("/../../secret.txt")[1],
			os.open("a/../../secret.txt", os.O_RDONLY), os.remove("..//secret.txt"),
			os.rename("../secret.txt", "mine.txt"),
		].join(" ")`))
		assert.Equal(t, "secret", fileContent(filepath.Join(outside, "secret.txt")))

		assert.Equal(t, "0", evalText(t, rt, `os.rename("copy.txt", "../../copy.txt")`))
		assert.FileExists(t, filepath.Join(dir, "copy.txt"))
		assert.NoFileExists(t, filepath.Join(outside, "copy.txt"))
	})

	t.Run("too many files", func(t *testing.T) {
		assert.Equal(t, "1024 -24 0 true", evalText(t, rt, `{
			const open = [];
			let fd;
			while ((fd = os.open("a.txt", os.O_RDONLY)) >= 0 && open.length < 5000) open.push(fd);
			const seen = [open.length, fd];
			for (const fd of open) os.close(fd);
			seen.push(os.close(os.open("a.txt", os.O_RDONLY)), std.loadFile("a.txt").length > 0);
			seen.join(" ")
		}`))
	})
}

func TestReadOnlyFiles(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{FS: fstest.MapFS{"dir/a.txt": {Data: []byte("text"), Mode: 0o644}}})

	assert.Equal(t, "text|., .., a.txt|0 4", evalText(t, rt, `[
		std.loadFile("dir/a.txt"), os.readdir("/dir")[0].sort().join(", "),
		os.stat("dir/a.txt")[1] + " " + os.stat("dir/a.txt")[0].size,
	].join("|")`))
	assert.Equal(t, "-30 -30 -30 -30 -30 2", evalText(t, rt, `[
		os.open("new.txt", os.O_WRONLY | os.O_CREAT, 0o600), os.open("dir/a.txt", os.O_RDWR), os.mkdir("new"),
		os.remove("dir/a.txt"), os.rename("dir/a.txt", "b.txt"), os.stat("missing")[1],
	].join(" ")`))
}

func TestCloseWritesFiles(t *testing.T) {
	dir := t.TempDir()
	rt := must(qjs.New(qjs.Option{CWD: dir}))
	evalText(t, rt, `globalThis.f = std.open("a.txt", "w"); f.puts("text"); 1`)
	rt.Close()
	assert.Equal(t, "text", fileContent(filepath.Join(dir, "a.txt")))
}

func TestFormat(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{})
	assert.Equal(t, strings.Join([]string{
		"    5", "5    ", "00005", "+5", "-5", "ff", "0XFF", "17", "a", "text  ", "te", "100%",
		"3.14", "  3.1", "1.500000", "1.5e+10", "0.0001", "1e-05", "-0.0", "1267650600228229401496703205376",
		"0.1000000000000000055511151231257827", "18446744073709551615", "inf",
		"0", "2", "4", "0.12", "0.38", "0.9", "1", "2e+01", "1e+02", "1.2e+01", "1.4e+01", "8e+22", "1e+01", "0.2",
	}, "|"), evalText(t, rt, `[
		["%5d", 5], ["%-5d", 5], ["%05d", 5], ["%+d", 5], ["%d", -5], ["%x", 255], ["%#X", 255], ["%o", 15],
		["%c", 97], ["%-6s", "text"], ["%.2s", "text"], ["100%%"], ["%.2f", 3.14159], ["%5.1f", 3.14159],
		["%f", 1.5], ["%.1e", 1.5e10], ["%g", 0.0001], ["%g", 0.00001], ["%.1f", -0.01], ["%.0f", 2 ** 100],
		["%.34f", 0.1], ["%lu", 2n ** 64n - 1n], ["%f", Infinity], 
		["%.0f", 0.5], ["%.0f", 2.5], ["%.0f", 3.5], ["%.2f", 0.125], ["%.2f", 0.375], ["%.1f", 0.95], ["%.0f", 1.4999],
		["%.0e", 25], ["%.0e", 95], ["%.1e", 12.5], ["%.1e", 13.5], ["%.0e", 8.5e22], ["%.0g", 9.5], ["%.1g", 0.25],
	].map((a) => std.sprintf(...a)).join("|")`))
}

func TestClocksAndRandomNumbers(t *testing.T) {
	seen := map[string]bool{}

	for range 10 {
		rt := must(qjs.New())
		seen[evalText(t, rt, "Math.random()")] = true

		assert.Equal(t, "true true true", evalText(t, rt, fmt.Sprintf(`[
			performance.now() < 5000, Math.abs(performance.timeOrigin - Date.now()) < 5000,
			Math.abs(Date.now() - %d) < 5000,
		].join(" ")`, time.Now().UnixMilli())))
		rt.Close()
	}

	assert.Len(t, seen, 10)
}

// The blocks of malloc must not overlap, also after many of them were changed and freed.
func TestAllocations(t *testing.T) {
	rt := newTestRuntime(t, qjs.Option{MemoryLimit: 256 << 20})
	assert.Equal(t, "0", evalText(t, rt, `{
		let seed = 1, wrong = 0;
		const random = (n) => (seed = (seed * 48271) % 2147483647) % n;
		const blocks = new Array(500);
		const check = (b) => { if (b && !b.every((x) => x === b[0])) wrong++; };
		for (let i = 0; i < 40000; i++) {
			const at = random(blocks.length);
			check(blocks[at]);
			const size = random(20) ? random(300) : random(100) ? random(20000) : random(2000000);
			blocks[at] = new Uint8Array(size).fill(random(256));
		}
		blocks.forEach(check);
		wrong
	}`))

	size := rt.Mem().Size()

	// Freed memory is used again.
	evalText(t, rt, "for (let i = 0; i < 1000; i++) new Uint8Array(1 << 20).fill(1); 1")
	assert.LessOrEqual(t, rt.Mem().Size(), size+4<<20)
}
