//go:build ((linux || darwin || windows) && (amd64 || arm64)) || (linux && arm)

package qjs

import (
	"encoding/binary"
	"errors"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

// These must match csrc/state.h.
const (
	fileOpen = iota
	fileClose
	fileRead
	fileWrite
	fileSeek
	fileStat
	fileLstat
	fileList
	fileMkdir
	fileRemove
	fileRename
	fileUtimes
)

// The error numbers and flags are those of Linux on all platforms, see csrc/libc/include.
const (
	errnoNoEntry     = 2
	errnoIO          = 5
	errnoBadFile     = 9
	errnoAccess      = 13
	errnoExists      = 17
	errnoIsDirectory = 21
	errnoInvalid     = 22
	errnoSeek        = 29
	errnoReadOnly    = 30

	openAccessMode = 3
	openWriteOnly  = 1
	openReadWrite  = 2
	openCreate     = 0o100
	openExclusive  = 0o200
	openTruncate   = 0o1000
	openAppend     = 0o2000

	modeSocket    = 0o140000
	modeLink      = 0o120000
	modeRegular   = 0o100000
	modeBlock     = 0o060000
	modeDirectory = 0o040000
	modeCharacter = 0o020000
	modeFIFO      = 0o010000
)

var errorNumbers = []struct {
	err    error
	number int64
}{
	{syscall.EPERM, 1},
	{syscall.EINTR, 4},
	{syscall.EBADF, errnoBadFile},
	{syscall.EBUSY, 16},
	{syscall.ENOTDIR, 20},
	{syscall.EISDIR, errnoIsDirectory},
	{syscall.EINVAL, errnoInvalid},
	{syscall.EMFILE, 24},
	{syscall.EFBIG, 27},
	{syscall.ENOSPC, 28},
	{syscall.ESPIPE, errnoSeek},
	{syscall.EROFS, errnoReadOnly},
	{syscall.EPIPE, 32},
	{syscall.ENOTEMPTY, 39},
}

// numberError is an error with a number of Linux.
type numberError int64

func (e numberError) Error() string { return "error number" }

func numberOf(err error) int64 {
	var number numberError
	if errors.As(err, &number) {
		return int64(number)
	}

	for _, entry := range errorNumbers {
		if errors.Is(err, entry.err) {
			return entry.number
		}
	}

	if number := systemErrorNumber(err); number != 0 {
		return number
	}

	switch {
	case errors.Is(err, fs.ErrNotExist):
		return errnoNoEntry
	case errors.Is(err, fs.ErrExist):
		return errnoExists
	case errors.Is(err, fs.ErrPermission):
		return errnoAccess
	case errors.Is(err, fs.ErrInvalid):
		return errnoInvalid
	default:
		return errnoIO
	}
}

// files holds the open files of an instance. Scripts see the directory root as "/", or system,
// which they can only read.
type files struct {
	root           string
	system         fs.FS
	open           map[uint64]fs.File
	stdout, stderr io.Writer
}

func newFiles(option Option) files {
	return files{
		root:   option.CWD,
		system: option.FS,
		open:   map[uint64]fs.File{},
		stdout: option.Stdout,
		stderr: option.Stderr,
	}
}

func (f *files) closeAll() {
	for descriptor, file := range f.open {
		_ = file.Close()

		delete(f.open, descriptor)
	}
}

// do runs an operation and returns its result, or a negative error number.
func (f *files) do(m *memory, args [4]uint64) int64 {
	result, err := f.run(m, args[0], args[1], args[2], args[3])
	if err != nil {
		return -numberOf(err)
	}

	return result
}

func (f *files) run(m *memory, operation, first, second, third uint64) (int64, error) {
	switch operation {
	case fileClose:
		file := f.open[first]
		if file == nil {
			return 0, numberError(errnoBadFile)
		}

		delete(f.open, first)

		return 0, file.Close()
	case fileRead, fileWrite:
		data, ok := m.Read(uint32(second), uint32(third))
		if !ok {
			return 0, numberError(errnoInvalid)
		}

		if operation == fileRead {
			return f.read(first, data)
		}

		return f.write(first, data)
	case fileSeek:
		file, ok := f.open[first].(io.Seeker)
		if !ok {
			return 0, numberError(errnoSeek)
		}

		return file.Seek(int64(second), int(third))
	}

	text, ok := m.ReadCString(uint32(first))
	if !ok {
		return 0, numberError(errnoInvalid)
	}

	if text == "" {
		return 0, numberError(errnoNoEntry)
	}

	name, err := f.name(text)
	if err != nil {
		return 0, err
	}

	switch operation {
	case fileOpen:
		return f.openFile(name, second, third)
	case fileStat, fileLstat:
		info, err := f.stat(name, operation == fileLstat)
		if err != nil {
			return 0, err
		}

		data, ok := m.Read(uint32(second), 3*wordSize)
		if !ok {
			return 0, numberError(errnoInvalid)
		}

		binary.LittleEndian.PutUint64(data, modeOf(info.Mode()))
		binary.LittleEndian.PutUint64(data[wordSize:], uint64(info.Size()))
		binary.LittleEndian.PutUint64(data[2*wordSize:], uint64(info.ModTime().UnixNano()))

		return 0, nil
	case fileList:
		return f.list(m, name, uint32(second), uint32(third))
	default:
		return 0, f.change(m, operation, name, second, third)
	}
}

// name returns the path below the root of a path that a script uses. Scripts can not leave the root.
func (f *files) name(text string) (string, error) {
	name := strings.TrimPrefix(path.Clean("/"+text), "/")
	if name == "" {
		name = "."
	}

	// The names of the operating system can have other rules.
	if f.system == nil && !filepath.IsLocal(filepath.FromSlash(name)) {
		return "", fs.ErrNotExist
	}

	return name, nil
}

// path returns the path of a file in the root directory.
func (f *files) path(name string) string { return filepath.Join(f.root, filepath.FromSlash(name)) }

func (f *files) openFile(name string, flags, mode uint64) (int64, error) {
	const maxFiles = 1024

	if len(f.open) >= maxFiles {
		return 0, syscall.EMFILE
	}

	var (
		file fs.File
		err  error
	)

	switch {
	case f.system != nil:
		if flags&(openAccessMode|openCreate|openTruncate) != 0 {
			return 0, numberError(errnoReadOnly)
		}

		file, err = f.system.Open(name)
	case f.root != "":
		file, err = os.OpenFile(f.path(name), systemFlags(flags), fs.FileMode(mode).Perm())
		// Not all systems have an error of their own for this.
		if err != nil && flags&openAccessMode != 0 {
			if info, statErr := os.Stat(f.path(name)); statErr == nil && info.IsDir() {
				err = numberError(errnoIsDirectory)
			}
		}
	default:
		err = fs.ErrNotExist
	}

	if err != nil {
		return 0, err
	}

	// The first ones are the standard files.
	descriptor := uint64(3)
	for f.open[descriptor] != nil {
		descriptor++
	}

	f.open[descriptor] = file

	return int64(descriptor), nil
}

func systemFlags(flags uint64) int {
	result := os.O_RDONLY

	switch flags & openAccessMode {
	case openWriteOnly:
		result = os.O_WRONLY
	case openReadWrite:
		result = os.O_RDWR
	}

	for flag, value := range map[uint64]int{
		openCreate:    os.O_CREATE,
		openExclusive: os.O_EXCL,
		openTruncate:  os.O_TRUNC,
		openAppend:    os.O_APPEND,
	} {
		if flags&flag != 0 {
			result |= value
		}
	}

	return result
}

func (f *files) read(descriptor uint64, data []byte) (int64, error) {
	// Scripts have no standard input.
	if descriptor == 0 {
		return 0, nil
	}

	file := f.open[descriptor]
	if file == nil {
		return 0, numberError(errnoBadFile)
	}

	size, err := file.Read(data)
	if size > 0 || err == nil || errors.Is(err, io.EOF) {
		return int64(size), nil
	}

	if info, statErr := file.Stat(); statErr == nil && info.IsDir() {
		err = numberError(errnoIsDirectory)
	}

	return 0, err
}

func (f *files) write(descriptor uint64, data []byte) (int64, error) {
	var writer io.Writer

	switch descriptor {
	case 1:
		writer = f.stdout
	case 2:
		writer = f.stderr
	default:
		writer, _ = f.open[descriptor].(io.Writer)
	}

	if writer == nil {
		return 0, numberError(errnoBadFile)
	}

	size, err := writer.Write(data)
	if err == nil && size < len(data) {
		err = io.ErrShortWrite
	}

	return int64(size), err
}

func (f *files) stat(name string, link bool) (fs.FileInfo, error) {
	switch {
	case f.system != nil:
		return fs.Stat(f.system, name)
	case f.root == "":
		return nil, fs.ErrNotExist
	case link:
		return os.Lstat(f.path(name))
	default:
		return os.Stat(f.path(name))
	}
}

func modeOf(mode fs.FileMode) uint64 {
	kind := uint64(modeRegular)

	switch {
	case mode.IsDir():
		kind = modeDirectory
	case mode&fs.ModeSymlink != 0:
		kind = modeLink
	case mode&fs.ModeNamedPipe != 0:
		kind = modeFIFO
	case mode&fs.ModeSocket != 0:
		kind = modeSocket
	case mode&fs.ModeCharDevice != 0:
		kind = modeCharacter
	case mode&fs.ModeDevice != 0:
		kind = modeBlock
	}

	return kind | uint64(mode.Perm())
}

// list writes the names of the files in a directory if there is enough space. It returns the
// size that they need.
func (f *files) list(m *memory, name string, address, size uint32) (int64, error) {
	var (
		entries []fs.DirEntry
		err     error
	)

	switch {
	case f.system != nil:
		entries, err = fs.ReadDir(f.system, name)
	case f.root != "":
		entries, err = os.ReadDir(f.path(name))
	default:
		err = fs.ErrNotExist
	}

	if err != nil {
		return 0, err
	}

	names := []byte(".\x00..\x00")
	for _, entry := range entries {
		names = append(append(names, entry.Name()...), 0)
	}

	if len(names) <= int(size) {
		data, ok := m.Read(address, uint32(len(names)))
		if !ok {
			return 0, numberError(errnoInvalid)
		}

		copy(data, names)
	}

	return int64(len(names)), nil
}

// change runs the operations that change the directory.
func (f *files) change(m *memory, operation uint64, name string, second, third uint64) error {
	if f.system != nil {
		return numberError(errnoReadOnly)
	}

	if f.root == "" {
		return fs.ErrNotExist
	}

	switch operation {
	case fileMkdir:
		return os.Mkdir(f.path(name), fs.FileMode(second).Perm())
	case fileRemove:
		if name == "." {
			return syscall.EBUSY
		}

		return os.Remove(f.path(name))
	case fileRename:
		to, ok := m.ReadCString(uint32(second))
		if !ok {
			return numberError(errnoInvalid)
		}

		target, err := f.name(to)
		if err != nil {
			return err
		}

		return os.Rename(f.path(name), f.path(target))
	case fileUtimes:
		return os.Chtimes(f.path(name), time.UnixMicro(int64(second)), time.UnixMicro(int64(third)))
	default:
		return numberError(errnoInvalid)
	}
}
