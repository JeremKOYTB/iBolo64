// SPDX-License-Identifier: GPL-3.0-or-later

// Package hostpath stands in for path/filepath: fwprep's paths keep '/' as their only
// separator, as its sources assume, and hostos translates them.
package hostpath

import (
	"errors"
	"io/fs"
	"path"
	"sort"
	"strings"

	os "idroid/tools/fwprep/hostos"
)

var SkipDir = fs.SkipDir

func Base(p string) string       { return path.Base(p) }
func Clean(p string) string      { return path.Clean(p) }
func Dir(p string) string        { return path.Dir(p) }
func Ext(p string) string        { return path.Ext(p) }
func Join(elem ...string) string { return path.Join(elem...) }
func FromSlash(p string) string  { return p }
func ToSlash(p string) string    { return p }

// Rel needs target below base, which is all fwprep asks for.
func Rel(base, target string) (string, error) {
	base, target = path.Clean(base), path.Clean(target)
	if base == target {
		return ".", nil
	}
	if rel, ok := strings.CutPrefix(target, strings.TrimSuffix(base, "/")+"/"); ok {
		return rel, nil
	}
	return "", errors.New("Rel: " + target + " is not below " + base)
}

// Glob matches the last component only.
func Glob(pattern string) ([]string, error) {
	dir, last := path.Split(pattern)
	if strings.ContainsAny(dir, "*?[") {
		return nil, errors.New("Glob: pattern in a directory name: " + pattern)
	}
	if _, err := path.Match(last, ""); err != nil {
		return nil, err
	}
	entries, err := os.ReadDir(path.Clean(dir))
	if err != nil {
		return nil, nil
	}
	var found []string
	for _, e := range entries {
		if ok, _ := path.Match(last, e.Name()); ok {
			found = append(found, path.Join(dir, e.Name()))
		}
	}
	sort.Strings(found)
	return found, nil
}

func WalkDir(root string, fn fs.WalkDirFunc) error {
	info, err := os.Lstat(root)
	if err != nil {
		err = fn(root, nil, err)
	} else {
		err = walk(root, fs.FileInfoToDirEntry(info), fn)
	}
	if err == fs.SkipDir || err == fs.SkipAll {
		return nil
	}
	return err
}

func walk(p string, d fs.DirEntry, fn fs.WalkDirFunc) error {
	if err := fn(p, d, nil); err != nil || !d.IsDir() {
		if err == fs.SkipDir && d.IsDir() {
			err = nil
		}
		return err
	}
	entries, err := os.ReadDir(p)
	if err != nil {
		if err = fn(p, d, err); err != nil {
			if err == fs.SkipDir {
				err = nil
			}
			return err
		}
	}
	for _, e := range entries {
		if err := walk(path.Join(p, e.Name()), e, fn); err != nil {
			if err == fs.SkipDir {
				break
			}
			return err
		}
	}
	return nil
}
