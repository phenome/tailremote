package main

import (
	"os"
	"os/exec"
	"testing"
)

func TestExplicitOffers(t *testing.T) {
	dir := t.TempDir()
	path := dir + "/猫"
	if os.WriteFile(path, []byte("selected"), 0600) != nil || os.Symlink(path, dir+"/link") != nil {
		t.Fatal("fixture")
	}
	for _, bad := range []string{dir, dir + "/link", dir + "/missing"} {
		var list hostOffers
		if list.add(bad) == nil {
			t.Fatal("accepted", bad)
		}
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
	if os.WriteFile(path, []byte("changed"), 0600) != nil || list.attach(&exec.Cmd{}, fullAccess) == nil {
		t.Fatal("accepted changed selection")
	}
}
