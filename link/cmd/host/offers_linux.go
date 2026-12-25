package main

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"strings"
	"syscall"
	"unicode"
	"unicode/utf8"
)

// One launcher, one admission. Keep the original inode pinned while pairing.
var selected hostOffers

type hostOffer struct {
	file  *os.File
	stamp string
}
type hostOffers []hostOffer

// Bind the descriptor at both handoffs, even for files with identical ctimes.
func offerStamp(st *syscall.Stat_t) string {
	return fmt.Sprintf("%d:%d:%d:%d.%d", st.Dev, st.Ino, st.Size, st.Ctim.Sec, st.Ctim.Nsec)
}

func (list *hostOffers) close() {
	for _, item := range *list {
		item.file.Close()
	}
	*list = nil
}

var (
	errInvalidOffer    = errors.New("Choose a regular file with a valid name")
	errUnreadableOffer = errors.New("Could not read file")
)

func (list *hostOffers) add(path string) error {
	if len(*list) >= 8 {
		return errors.New("at most eight offers")
	}
	// O_PATH avoids opening devices or waiting on pipes before checking type.
	const pathOnly = 0x200000 | syscall.O_NOFOLLOW | syscall.O_CLOEXEC
	root := "."
	if strings.HasPrefix(path, "/") {
		root = "/"
	}
	fd, err := syscall.Open(root, pathOnly, 0)
	if err != nil {
		return errUnreadableOffer
	}
	defer func() { syscall.Close(fd) }()
	parts := strings.Split(path, "/")
	name := parts[len(parts)-1]
	if name == "" || name == "." || name == ".." || !utf8.ValidString(name) || len(name) > 180 ||
		strings.ContainsAny(name, "\\:") || strings.IndexFunc(name, unicode.IsControl) >= 0 {
		return errInvalidOffer
	}
	for _, part := range parts {
		if part == "" || part == "." {
			continue
		}
		child, err := syscall.Openat(fd, part, pathOnly, 0)
		if err == syscall.ENOENT {
			return errors.New("File not found")
		}
		if err == syscall.ENOTDIR || err == syscall.ENAMETOOLONG || err == syscall.EINVAL {
			return errInvalidOffer
		}
		if err != nil {
			return errUnreadableOffer
		}
		syscall.Close(fd)
		fd = child
	}
	return list.addPinned(fd, name)
}

func (list *hostOffers) addPinned(fd int, name string) error {
	var st syscall.Stat_t
	if syscall.Fstat(fd, &st) != nil {
		return errUnreadableOffer
	}
	if st.Nlink == 0 {
		return errors.New("Offer withdrawn")
	}
	if st.Mode&syscall.S_IFMT != syscall.S_IFREG {
		return errInvalidOffer
	}
	if st.Size > 64<<20 {
		return errors.New("File too large")
	}
	read, err := syscall.Open(fmt.Sprintf("/proc/self/fd/%d", fd), syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return errUnreadableOffer
	}
	*list = append(*list, hostOffer{os.NewFile(uintptr(read), name), offerStamp(&st)})
	return nil
}

func (list hostOffers) attach(cmd *exec.Cmd, g grants) error {
	if len(list) != 0 && !g.has(fileGrant) {
		return errors.New("--offer requires --files or --full-access")
	}
	for _, item := range list {
		var st syscall.Stat_t
		switch {
		case syscall.Fstat(int(item.file.Fd()), &st) != nil:
			cmd.Args = append(cmd.Args, "--offer-error", "read_failed", item.file.Name())
		case st.Nlink == 0 || offerStamp(&st) != item.stamp:
			cmd.Args = append(cmd.Args, "--offer-error", "withdrawn", item.file.Name())
		default:
			cmd.ExtraFiles = append(cmd.ExtraFiles, item.file)
			cmd.Args = append(cmd.Args, "--offer-fd", item.stamp, item.file.Name())
		}
	}
	return nil
}
