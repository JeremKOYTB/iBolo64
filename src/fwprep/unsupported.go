// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"errors"
	"io"
	"os"
)

// Replaces macapps.go and localfd.go, which need Unix descriptors.

const quarantineAttr = "user.com.apple.quarantine"

var errDMGFormat = errors.New("unsupported disk image")

type appFile struct {
	io.ReaderAt
	size       int64
	executable bool
}

func imageQuarantine(int) ([]byte, error) { return nil, nil }

func macAppsCmd([]string) error { return errors.New("mac-apps is not supported on Windows") }

func receiveFirmwareFD(string) (*os.File, error) {
	return nil, errors.New("-local-ipsw-socket is not supported on Windows")
}
