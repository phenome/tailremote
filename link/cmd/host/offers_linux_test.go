package main

import (
	"os"
	"os/exec"
	"strings"
	"syscall"
	"testing"
)

func TestExplicitOffers(t *testing.T) {
	dir := t.TempDir()
	path := dir + "/猫"
	if os.WriteFile(path, []byte("selected"), 0600) != nil || os.Symlink(path, dir+"/link") != nil {
		t.Fatal("fixture")
	}
	if err := os.WriteFile(dir+"/private", nil, 0); err != nil {
		t.Fatal(err)
	}
	const invalid = "Choose a regular file with a valid name"
	cases := map[string]string{
		dir: invalid, dir + "/link": invalid, dir + "/bad:name": invalid,
		path + "/child": invalid, dir + "/missing": "File not found",
		dir + "/missing/child": "File not found",
	}
	if os.Geteuid() != 0 {
		cases[dir+"/private"] = "Could not read file"
	}
	for bad, want := range cases {
		var list hostOffers
		if err := list.add(bad); err == nil || err.Error() != want {
			t.Errorf("add(%q) = %v, want %s", bad, err, want)
		}
		list.close()
	}
	var list hostOffers
	defer list.close()
	if list.add(path) != nil {
		t.Fatal("regular file rejected")
	}
	var cmd exec.Cmd
	if list.attach(&cmd, clipGrant) == nil || len(cmd.ExtraFiles) != 0 {
		t.Fatal("clipboard enabled files")
	}
	if list.attach(&cmd, fileGrant) != nil || len(cmd.ExtraFiles) != 1 || cmd.Args[len(cmd.Args)-1] != "猫" {
		t.Fatal("missing explicit offer")
	}
}

func TestMixedOffersAtPairing(t *testing.T) {
	dir := t.TempDir()
	var list hostOffers
	defer list.close()
	for _, name := range []string{"changed", "closed", "gone", "replaced", "healthy"} {
		path := dir + "/" + name
		if os.WriteFile(path, []byte("selected"), 0600) != nil || list.add(path) != nil {
			t.Fatal("fixture")
		}
	}
	if os.WriteFile(dir+"/changed", []byte("edited"), 0600) != nil ||
		os.Remove(dir+"/gone") != nil ||
		syscall.Dup3(int(list[4].file.Fd()), int(list[3].file.Fd()), syscall.O_CLOEXEC) != nil ||
		list[1].file.Close() != nil {
		t.Fatal("invalidate selections")
	}
	var cmd exec.Cmd
	if err := list.attach(&cmd, fullAccess); err != nil {
		t.Fatal(err)
	}
	if len(cmd.ExtraFiles) != 1 || cmd.ExtraFiles[0].Name() != "healthy" {
		t.Fatal("expected only the original healthy descriptor")
	}
	want := "--offer-error withdrawn changed --offer-error read_failed closed --offer-error withdrawn gone --offer-error withdrawn replaced --offer-fd "
	if len(cmd.Args) != 15 || !strings.HasPrefix(strings.Join(cmd.Args, " "), want) ||
		cmd.Args[14] != "healthy" || strings.Contains(strings.Join(cmd.Args, " "), dir) {
		t.Fatal("missing safe per-offer status")
	}
}

func TestInitialOfferStat(t *testing.T) {
	file, err := os.CreateTemp(t.TempDir(), "offer")
	if err != nil {
		t.Fatal(err)
	}
	defer file.Close()
	if err := os.Remove(file.Name()); err != nil {
		t.Fatal(err)
	}
	var list hostOffers
	defer list.close()
	for fd, want := range map[int]string{int(file.Fd()): "Offer withdrawn", -1: "Could not read file"} {
		if err := list.addPinned(fd, "offer"); err == nil || err.Error() != want {
			t.Errorf("addPinned(%d) = %v, want %s", fd, err, want)
		}
	}
	if len(list) != 0 {
		t.Fatal("unexpected offer")
	}
}
