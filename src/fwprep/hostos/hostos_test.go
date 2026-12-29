// SPDX-License-Identifier: GPL-3.0-or-later

package hostos

import (
	"io/fs"
	"os"
	"path"
	"strings"
	"testing"

	"golang.org/x/sys/windows"
)

func check(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func root(t *testing.T) string { return strings.ReplaceAll(t.TempDir(), `\`, "/") }

func TestNames(t *testing.T) {
	r := root(t)
	names := []string{"a:b", "q?", "dot.", "space ", "con", "back\\slash", "snow\u2603", "tab\t", "plain"}
	for _, n := range names {
		check(t, WriteFile(path.Join(r, n), []byte(n), 0o644))
	}
	entries, err := ReadDir(r)
	check(t, err)
	found := map[string]bool{}
	for _, e := range entries {
		found[e.Name()] = true
	}
	for _, n := range names {
		b, err := ReadFile(path.Join(r, n))
		check(t, err)
		if string(b) != n || !found[n] {
			t.Errorf("%q: read %q, listed %v", n, b, found[n])
		}
	}
	if len(entries) != len(names) {
		t.Errorf("%d entries, want %d", len(entries), len(names))
	}
}

func TestLinks(t *testing.T) {
	r := root(t)
	check(t, MkdirAll(r+"/private/var/db", 0o755))
	check(t, Symlink("private/var", r+"/var"))
	check(t, Symlink("../var/db", r+"/private/db"))
	check(t, WriteFile(r+"/private/db/file", []byte("text"), 0o644))
	b, err := ReadFile(r + "/var/db/file")
	check(t, err)
	if string(b) != "text" {
		t.Errorf("through links: %q", b)
	}
	check(t, Symlink("file", r+"/var/db/again"))
	if b, err = ReadFile(r + "/var/db/again"); err != nil || string(b) != "text" {
		t.Errorf("link to a file: %q, %v", b, err)
	}
	if target, err := Readlink(r + "/private/db"); err != nil || target != "../var/db" {
		t.Errorf("Readlink: %q, %v", target, err)
	}
	info, err := Lstat(r + "/var")
	check(t, err)
	if info.Mode()&fs.ModeSymlink == 0 {
		t.Errorf("Lstat: %v", info.Mode())
	}
	if info, err = Stat(r + "/var"); err != nil || !info.IsDir() {
		t.Errorf("Stat: %v", err)
	}
	check(t, Symlink("loop", r+"/loop"))
	check(t, Symlink("/usr/share", r+"/absolute"))
	for _, p := range []string{"/loop", "/absolute", "/none/file"} {
		if _, err := Stat(r + p); !IsNotExist(err) {
			t.Errorf("%s: %v", p, err)
		}
	}
	check(t, Remove(r+"/var"))
	if _, err := Stat(r + "/private/var/db/file"); err != nil {
		t.Errorf("removing a link: %v", err)
	}
}

func mode(t *testing.T, p string) uint32 {
	host, err := Host(p)
	check(t, err)
	w, err := windows.UTF16PtrFromString(host)
	check(t, err)
	h, err := windows.CreateFile(w, windows.FILE_READ_EA, 7, nil, windows.OPEN_EXISTING, windows.FILE_FLAG_BACKUP_SEMANTICS, 0)
	check(t, err)
	defer windows.CloseHandle(h)
	m, err := Attribute(h, ModeAttribute)
	if err != nil {
		return 0
	}
	return m
}

func TestModes(t *testing.T) {
	r := root(t)
	check(t, WriteFile(r+"/usual", nil, 0o644))
	check(t, WriteFile(r+"/tool", nil, 0o755|fs.ModeSetuid))
	check(t, Mkdir(r+"/keys", 0o700))
	check(t, Mkdir(r+"/tmp", 0o755))
	check(t, Chmod(r+"/tmp", 0o777|fs.ModeSticky))
	check(t, WriteFile(r+"/back", nil, 0o600))
	check(t, Chmod(r+"/back", 0o644))
	for p, want := range map[string]uint32{"/usual": 0, "/tool": 0o104755, "/keys": 0o040700, "/tmp": 0o041777, "/back": 0o100644} {
		if got := mode(t, r+p); got != want {
			t.Errorf("%s: %o, want %o", p, got, want)
		}
	}
}

func TestLongPathAndReplace(t *testing.T) {
	r := root(t)
	p := r
	for range 12 {
		p = path.Join(p, strings.Repeat("long", 12))
	}
	check(t, MkdirAll(p, 0o755))
	f, err := CreateTemp(p, "x.plist.tmp-*")
	check(t, err)
	_, err = f.WriteString("new")
	check(t, err)
	check(t, f.Close())
	check(t, WriteFile(p+"/x.plist", []byte("old"), 0o644))
	check(t, Rename(f.Name(), p+"/x.plist"))
	if b, err := ReadFile(p + "/x.plist"); err != nil || string(b) != "new" {
		t.Errorf("%q, %v", b, err)
	}
	check(t, RemoveAll(r+"/"+strings.Repeat("long", 12)))
	if left, _ := os.ReadDir(r); len(left) != 0 {
		t.Errorf("left: %v", left)
	}
}
