package db

import (
	"path/filepath"
	"testing"
)

func TestDeviceMemory(t *testing.T) {
	store, err := Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	if _, err := store.CreateDeviceWithID("d1", "desk", "tok"); err != nil {
		t.Fatal(err)
	}
	if got := store.GetMemory("d1"); len(got) != 0 {
		t.Fatalf("expected empty memory, got %v", got)
	}
	mem, err := store.AppendMemory("d1", "nama pengguna adalah Rudi")
	if err != nil || len(mem) != 1 {
		t.Fatalf("append: mem=%v err=%v", mem, err)
	}
	// de-dupe
	mem, err = store.AppendMemory("d1", "Nama pengguna adalah Rudi")
	if err != nil || len(mem) != 1 {
		t.Fatalf("dedupe: mem=%v err=%v", mem, err)
	}
	for i := 0; i < 10; i++ {
		_, _ = store.AppendMemory("d1", "fakta "+string(rune('a'+i)))
	}
	mem = store.GetMemory("d1")
	if len(mem) > maxDeviceMemory {
		t.Fatalf("memory grew past cap: %d", len(mem))
	}
}
