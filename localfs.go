package qjs

import (
	"io/fs"
	"path/filepath"

	"github.com/tetratelabs/wazero"
	experimentalsys "github.com/tetratelabs/wazero/experimental/sys"
	"github.com/tetratelabs/wazero/experimental/sysfs"
	"github.com/tetratelabs/wazero/sys"
)

// localFS is the directory of Option.CWD. The names of files follow the rules of the operating
// system, and names of other places are refused with the error that wazero has for them.
type localFS struct {
	experimentalsys.FS
}

// withLocalFS returns the configuration with the directory as "/".
func withLocalFS(dir string) wazero.FSConfig {
	config := wazero.NewFSConfig()
	if extended, ok := config.(sysfs.FSConfig); ok {
		return extended.WithSysFSMount(localFS{FS: sysfs.DirFS(dir)}, "/")
	}

	return config
}

func checkName(name string) experimentalsys.Errno {
	if !filepath.IsLocal(filepath.FromSlash(name)) {
		return experimentalsys.EPERM
	}

	return 0
}

func (l localFS) OpenFile(
	name string, flag experimentalsys.Oflag, perm fs.FileMode,
) (experimentalsys.File, experimentalsys.Errno) {
	if errno := checkName(name); errno != 0 {
		return nil, errno
	}

	return l.FS.OpenFile(name, flag, perm)
}

func (l localFS) Lstat(name string) (sys.Stat_t, experimentalsys.Errno) {
	if errno := checkName(name); errno != 0 {
		return sys.Stat_t{}, errno
	}

	return l.FS.Lstat(name)
}

func (l localFS) Stat(name string) (sys.Stat_t, experimentalsys.Errno) {
	if errno := checkName(name); errno != 0 {
		return sys.Stat_t{}, errno
	}

	return l.FS.Stat(name)
}

func (l localFS) Mkdir(name string, perm fs.FileMode) experimentalsys.Errno {
	if errno := checkName(name); errno != 0 {
		return errno
	}

	return l.FS.Mkdir(name, perm)
}

func (l localFS) Chmod(name string, perm fs.FileMode) experimentalsys.Errno {
	if errno := checkName(name); errno != 0 {
		return errno
	}

	return l.FS.Chmod(name, perm)
}

func (l localFS) Rename(from, to string) experimentalsys.Errno {
	if errno := checkName(from); errno != 0 {
		return errno
	}

	if errno := checkName(to); errno != 0 {
		return errno
	}

	return l.FS.Rename(from, to)
}

func (l localFS) Rmdir(name string) experimentalsys.Errno {
	if errno := checkName(name); errno != 0 {
		return errno
	}

	return l.FS.Rmdir(name)
}

func (l localFS) Unlink(name string) experimentalsys.Errno {
	if errno := checkName(name); errno != 0 {
		return errno
	}

	return l.FS.Unlink(name)
}

func (l localFS) Link(oldName, newName string) experimentalsys.Errno {
	if errno := checkName(oldName); errno != 0 {
		return errno
	}

	if errno := checkName(newName); errno != 0 {
		return errno
	}

	return l.FS.Link(oldName, newName)
}

// Symlink does not check the target, which is only text here.
func (l localFS) Symlink(target, name string) experimentalsys.Errno {
	if errno := checkName(name); errno != 0 {
		return errno
	}

	return l.FS.Symlink(target, name)
}

func (l localFS) Readlink(name string) (string, experimentalsys.Errno) {
	if errno := checkName(name); errno != 0 {
		return "", errno
	}

	return l.FS.Readlink(name)
}

func (l localFS) Utimens(name string, atim, mtim int64) experimentalsys.Errno {
	if errno := checkName(name); errno != 0 {
		return errno
	}

	return l.FS.Utimens(name, atim, mtim)
}
