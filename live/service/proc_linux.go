//go:build linux

package main

import "syscall"

// workerProcAttr puts the worker in its own process group (so cancel stops
// all of it) and has Linux stop it if the service itself dies.
func workerProcAttr() *syscall.SysProcAttr {
	return &syscall.SysProcAttr{Setpgid: true, Pdeathsig: syscall.SIGKILL}
}
