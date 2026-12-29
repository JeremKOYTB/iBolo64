// SPDX-License-Identifier: GPL-3.0-or-later

// Package hostunix stands in for golang.org/x/sys/unix: the extended attributes that hold a
// guest file's mode and owner. Other attributes are only on files of disk images that the
// guest mounts, which are not supported yet.
package hostunix

import (
	"encoding/binary"
	"io/fs"
	"syscall"

	"golang.org/x/sys/windows"

	"idroid/tools/fwprep/hostos"
)

const (
	E2BIG      = syscall.E2BIG
	ENOSPC     = syscall.ENOSPC
	ERANGE     = syscall.ERANGE
	ENOSYS     = syscall.ENOSYS
	ENOTSUP    = syscall.ENOTSUP
	EOPNOTSUPP = syscall.EOPNOTSUPP

	O_NOFOLLOW = 0 // a guest link is an ordinary file to Windows
)

const (
	modeName  = "user.idroid.mode"
	ownerName = "user.idroid.owner"
)

func Fgetxattr(fd int, name string, dest []byte) (int, error) {
	h := windows.Handle(fd)
	switch name {
	case modeName:
		mode, err := hostos.Attribute(h, hostos.ModeAttribute)
		if err != nil {
			return 0, err
		}
		binary.LittleEndian.PutUint16(dest, uint16(mode&0o7777))
		return 2, nil
	case ownerName:
		uid, err := hostos.Attribute(h, hostos.UIDAttribute)
		if err != nil {
			return 0, err
		}
		gid, err := hostos.Attribute(h, hostos.GIDAttribute)
		if err != nil {
			return 0, err
		}
		binary.LittleEndian.PutUint32(dest, uid)
		binary.LittleEndian.PutUint32(dest[4:], gid)
		return 8, nil
	}
	return 0, ENOTSUP
}

func Fsetxattr(fd int, name string, value []byte, flags int) error {
	h := windows.Handle(fd)
	switch {
	case name == modeName && len(value) == 2:
		bits := binary.LittleEndian.Uint16(value)
		mode := fs.FileMode(bits & 0o777)
		if bits&0o4000 != 0 {
			mode |= fs.ModeSetuid
		}
		if bits&0o2000 != 0 {
			mode |= fs.ModeSetgid
		}
		if bits&0o1000 != 0 {
			mode |= fs.ModeSticky
		}
		return hostos.SetMode(h, mode, false)
	case name == ownerName && len(value) == 8:
		if err := hostos.SetAttribute(h, hostos.UIDAttribute, binary.LittleEndian.Uint32(value)); err != nil {
			return err
		}
		return hostos.SetAttribute(h, hostos.GIDAttribute, binary.LittleEndian.Uint32(value[4:]))
	}
	return ENOTSUP
}

func Setxattr(path, name string, value []byte, flags int) error {
	f, err := hostos.OpenFile(path, hostos.O_RDWR, 0)
	if err != nil {
		return err
	}
	defer f.Close()
	return Fsetxattr(int(f.Fd()), name, value, flags)
}

func Lsetxattr(path, name string, value []byte, flags int) error { return ENOTSUP }

type Statfs_t struct {
	Bavail uint64
	Bsize  int64
}

func Statfs(path string, st *Statfs_t) error {
	host, err := hostos.Host(path)
	if err != nil {
		return err
	}
	w, err := windows.UTF16PtrFromString(host)
	if err != nil {
		return err
	}
	st.Bsize = 1
	return windows.GetDiskFreeSpaceEx(w, &st.Bavail, nil, nil)
}
