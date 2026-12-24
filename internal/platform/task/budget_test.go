package task

import (
	"strings"
	"testing"
	"time"
)

func TestResultFromCursorBudgetPaginatesAndAdvances(t *testing.T) {
	m := newManager(1024, 2, func() time.Time { return time.Unix(1000, 0) })
	if _, _, err := m.Start("s1", "r1", time.Minute); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 4; i++ {
		if _, err := m.AppendOutput("s1", "r1", StreamStdout, strings.Repeat("a", 60)); err != nil {
			t.Fatal(err)
		}
	}
	page1, err := m.ResultFromCursorBudget("s1", "r1", 0, 100)
	if err != nil {
		t.Fatal(err)
	}
	if len(page1.Chunks) != 1 || page1.NextCursor != 1 {
		t.Fatalf("page1 got %d chunks next=%d, want 1/1", len(page1.Chunks), page1.NextCursor)
	}
	page2, err := m.ResultFromCursorBudget("s1", "r1", 1, 130)
	if err != nil {
		t.Fatal(err)
	}
	if len(page2.Chunks) != 2 || page2.NextCursor != 3 {
		t.Fatalf("page2 got %d chunks next=%d, want 2/3", len(page2.Chunks), page2.NextCursor)
	}
	page3, err := m.ResultFromCursorBudget("s1", "r1", 3, 130)
	if err != nil {
		t.Fatal(err)
	}
	if len(page3.Chunks) != 1 || page3.NextCursor != 4 {
		t.Fatalf("page3 got %d chunks next=%d, want 1/4", len(page3.Chunks), page3.NextCursor)
	}
	// Single chunk larger than budget must still make forward progress.
	single, err := m.ResultFromCursorBudget("s1", "r1", 0, 10)
	if err != nil {
		t.Fatal(err)
	}
	if len(single.Chunks) != 1 || single.NextCursor != 1 {
		t.Fatalf("oversized single chunk stalled: len=%d next=%d", len(single.Chunks), single.NextCursor)
	}
}

func TestAppendOutputDetailedTracksTruncationTransition(t *testing.T) {
	m := newManager(10, 2, func() time.Time { return time.Unix(1000, 0) })
	if _, _, err := m.Start("s1", "r1", time.Minute); err != nil {
		t.Fatal(err)
	}
	_, appended, newlyTrunc, err := m.AppendOutputDetailed("s1", "r1", StreamStdout, "123456")
	if err != nil || !appended || newlyTrunc {
		t.Fatalf("first append: appended=%v newlyTrunc=%v err=%v", appended, newlyTrunc, err)
	}
	_, appended, newlyTrunc, err = m.AppendOutputDetailed("s1", "r1", StreamStdout, "7890abcd")
	if err != nil || !appended || !newlyTrunc {
		t.Fatalf("truncating append: appended=%v newlyTrunc=%v err=%v", appended, newlyTrunc, err)
	}
	_, appended, newlyTrunc, err = m.AppendOutputDetailed("s1", "r1", StreamStdout, "more")
	if err != nil || appended || newlyTrunc {
		t.Fatalf("post-truncation append must be silent: appended=%v newlyTrunc=%v err=%v", appended, newlyTrunc, err)
	}
}
