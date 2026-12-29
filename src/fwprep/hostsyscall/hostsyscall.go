// SPDX-License-Identifier: GPL-3.0-or-later

// Package hostsyscall stands in for the parts of syscall that Windows lacks.
package hostsyscall

import (
	"syscall"
	"unsafe"

	"golang.org/x/sys/windows"
)

const (
	PROT_READ   = 1
	PROT_WRITE  = 2
	MAP_SHARED  = 1
	MAP_PRIVATE = 2
	LOCK_EX     = 2
	LOCK_UN     = 8
	EINTR       = syscall.EINTR
)

// Stat_t is never what a file's information holds here.
type Stat_t struct{ Dev, Ino uint64 }

// Umask does nothing: hostos stores the mode it is given.
func Umask(int) int { return 0 }

func Sync() {}

// Mmap maps a file for reading, or shared and writable.
func Mmap(fd int, offset int64, length, prot, flags int) ([]byte, error) {
	if offset != 0 || length <= 0 || prot&PROT_WRITE != 0 && flags != MAP_SHARED {
		return nil, syscall.EINVAL
	}
	protection, access := uint32(windows.PAGE_READONLY), uint32(windows.FILE_MAP_READ)
	if prot&PROT_WRITE != 0 {
		protection, access = windows.PAGE_READWRITE, windows.FILE_MAP_WRITE
	}
	m, err := windows.CreateFileMapping(windows.Handle(fd), nil, protection, 0, 0, nil)
	if err != nil {
		return nil, err
	}
	defer windows.CloseHandle(m)
	at, err := windows.MapViewOfFile(m, access, 0, 0, uintptr(length))
	if err != nil {
		return nil, err
	}
	return unsafe.Slice(*(**byte)(unsafe.Pointer(&at)), length), nil
}

func Munmap(b []byte) error { return windows.UnmapViewOfFile(uintptr(unsafe.Pointer(&b[0]))) }

func Flock(fd, how int) error {
	var at windows.Overlapped
	if how == LOCK_UN {
		return windows.UnlockFileEx(windows.Handle(fd), 0, 1, 0, &at)
	}
	return windows.LockFileEx(windows.Handle(fd), windows.LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &at)
}
