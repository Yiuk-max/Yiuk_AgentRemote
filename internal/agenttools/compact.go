package agenttools

import (
	"encoding/json"
	"fmt"
	"strings"
)

// screenMark describes one drawn UIA Set-of-Marks label returned by screenshot(marks=true).
// Center uses the screenshot pixel coordinates of the same screenshot_id.
type screenMark struct {
	Mark         int      `json:"mark"`
	Element      string   `json:"element"`
	Role         string   `json:"role"`
	Name         string   `json:"name"`
	Center       []int    `json:"center"`
	Actions      []string `json:"actions,omitempty"`
	AutomationID string   `json:"automation_id,omitempty"`
}

func truncateCompact(s string, maxRunes int) string {
	s = strings.Join(strings.Fields(s), " ")
	r := []rune(s)
	if len(r) <= maxRunes {
		return s
	}
	return string(r[:maxRunes]) + "..."
}

func formatCompactMarks(marks []screenMark) string {
	if len(marks) == 0 {
		return ""
	}
	var b strings.Builder
	for i, m := range marks {
		if i > 0 {
			b.WriteByte('\n')
		}
		if m.Element != "" {
			b.WriteString(m.Element)
		} else {
			fmt.Fprintf(&b, "#%d", m.Mark)
		}
		if m.Role != "" {
			b.WriteByte(' ')
			b.WriteString(m.Role)
		}
		if m.Name != "" {
			fmt.Fprintf(&b, " %q", truncateCompact(m.Name, 50))
		}
		if len(m.Center) == 2 {
			fmt.Fprintf(&b, " @%d,%d", m.Center[0], m.Center[1])
		}
		if len(m.Actions) > 0 {
			fmt.Fprintf(&b, " [%s]", strings.Join(m.Actions, ","))
		}
	}
	return b.String()
}

// formatCompactSnapshot renders an inspect_window or browser_snapshot response into a
// token-efficient line-per-element view for LLMs (especially text-only reasoning models).
func formatCompactSnapshot(data map[string]any) string {
	if data == nil {
		return ""
	}
	var b strings.Builder
	var header []string
	if title, _ := data["title"].(string); title != "" {
		header = append(header, fmt.Sprintf("title=%q", truncateCompact(title, 60)))
	}
	if url, _ := data["url"].(string); url != "" {
		header = append(header, fmt.Sprintf("url=%q", truncateCompact(url, 80)))
	}
	if handle, _ := data["handle"].(string); handle != "" {
		header = append(header, "handle="+handle)
	}
	if pid, ok := data["pid"]; ok && pid != nil {
		header = append(header, fmt.Sprintf("pid=%v", pid))
	}
	if fw, _ := data["framework"].(string); fw != "" {
		header = append(header, fw)
	}
	if cs, _ := data["coordinate_space"].(string); cs != "" {
		header = append(header, cs)
	}
	if snap, _ := data["snapshot_id"].(string); snap != "" {
		header = append(header, "snap="+snap)
	}
	if total, ok := data["total_count"]; ok && total != nil {
		header = append(header, fmt.Sprintf("(%v/%v)", data["count"], total))
	} else if count, ok := data["count"]; ok && count != nil {
		header = append(header, fmt.Sprintf("(%v)", count))
	}
	if len(header) > 0 {
		b.WriteString(strings.Join(header, " "))
	}

	elements, _ := data["elements"].([]any)
	for _, raw := range elements {
		row, ok := raw.(map[string]any)
		if !ok {
			continue
		}
		if b.Len() > 0 {
			b.WriteByte('\n')
		}
		el, _ := row["element"].(string)
		role, _ := row["role"].(string)
		name, _ := row["name"].(string)
		b.WriteString(el)
		if role != "" {
			b.WriteByte(' ')
			b.WriteString(role)
		}
		if name != "" {
			fmt.Fprintf(&b, " %q", truncateCompact(name, 60))
		}
		if actions, ok := row["actions"].([]any); ok && len(actions) > 0 {
			acts := make([]string, 0, len(actions))
			for _, a := range actions {
				if s, ok := a.(string); ok && s != "" {
					acts = append(acts, s)
				}
			}
			if len(acts) > 0 {
				fmt.Fprintf(&b, " [%s]", strings.Join(acts, ","))
			}
		}
		if val, ok := row["value"].(string); ok && val != "" {
			fmt.Fprintf(&b, " val=%q", truncateCompact(val, 40))
		}
		var flags []string
		if en, ok := row["enabled"].(bool); ok && !en {
			flags = append(flags, "disabled")
		}
		if focused, ok := row["focused"].(bool); ok && focused {
			flags = append(flags, "focused")
		}
		if checked, ok := row["checked"].(bool); ok && checked {
			flags = append(flags, "checked")
		}
		if selected, ok := row["selected"].(bool); ok && selected {
			flags = append(flags, "selected")
		}
		if len(flags) > 0 {
			fmt.Fprintf(&b, " (%s)", strings.Join(flags, ","))
		}
	}
	if hasMore, ok := data["has_more"].(bool); ok && hasMore {
		fmt.Fprintf(&b, "\n... more elements: pass offset=%v", data["next_offset"])
	} else if trunc, ok := data["truncated"].(bool); ok && trunc {
		b.WriteString("\n... truncated")
	}
	return b.String()
}

// formatCompactDiff renders a compact diff summary for an observation that carries
// a since-diff, falling back to formatCompactSnapshot when no diff is present.
func formatCompactDiff(obs map[string]any) string {
	if obs == nil {
		return ""
	}
	diff, ok := obs["diff"].(map[string]any)
	if !ok || len(diff) == 0 {
		return formatCompactSnapshot(obs)
	}
	added, _ := diff["added"].([]any)
	changed, _ := diff["changed"].([]any)
	removed, _ := diff["removed"].([]any)
	partial, _ := diff["partial"].(bool)
	if partial && len(added) == 0 && len(changed) == 0 && len(removed) == 0 {
		return formatCompactSnapshot(obs)
	}
	var b strings.Builder
	snap, _ := obs["snapshot_id"].(string)
	fmt.Fprintf(&b, "snap=%s diff: +%d ~%d -%d", snap, len(added), len(changed), len(removed))
	if partial {
		b.WriteString(" (partial)")
	}
	interesting := map[string]bool{}
	for _, list := range [][]any{added, changed} {
		for _, item := range list {
			if ref, ok := item.(string); ok {
				interesting[ref] = true
			}
		}
	}
	if len(interesting) > 0 {
		elements, _ := obs["elements"].([]any)
		for _, raw := range elements {
			row, ok := raw.(map[string]any)
			if !ok {
				continue
			}
			ref, _ := row["element"].(string)
			if !interesting[ref] {
				continue
			}
			name, _ := row["name"].(string)
			role, _ := row["role"].(string)
			fmt.Fprintf(&b, "\n%s %s %q", ref, role, truncateCompact(name, 50))
			if val, ok := row["value"].(string); ok && val != "" {
				fmt.Fprintf(&b, " val=%q", truncateCompact(val, 40))
			}
		}
	}
	if len(removed) > 0 {
		refs := make([]string, 0, len(removed))
		for _, r := range removed {
			if s, ok := r.(string); ok {
				refs = append(refs, s)
			}
		}
		if len(refs) > 0 {
			fmt.Fprintf(&b, "\nremoved: %s", strings.Join(refs, ", "))
		}
	}
	return b.String()
}

// CompactResponseText formats a tool response concisely for LLM context windows
// when a compact textual view is available (avoiding duplicating huge raw element trees).
// Falls back to standard JSON marshaling for ordinary responses.
func CompactResponseText(resp Response) (string, bool) {
	if !resp.OK {
		return "", false
	}
	data, ok := resp.Data.(map[string]any)
	if !ok {
		return "", false
	}
	compact, _ := data["observation_compact"].(string)
	if compact == "" {
		compact, _ = data["compact"].(string)
	}
	if compact == "" {
		compact, _ = data["marks_compact"].(string)
	}
	if compact == "" {
		return "", false
	}
	// Build a small metadata envelope without repeating heavy element/tree arrays.
	meta := map[string]any{}
	for _, key := range []string{
		"session_id", "screenshot_id", "snapshot_id", "target_id",
		"width", "height", "scale", "coordinate_space",
		"count", "total_count", "next_offset", "has_more", "truncated",
		"marked_count", "uia_available", "mark_source",
		"framework", "compatibility", "pixel_fallback",
		"completed", "auto_dismissed",
		"timed_out", "attempts", "waited_ms", "diff",
	} {
		if v, exists := data[key]; exists {
			meta[key] = v
		}
	}
	header, err := json.Marshal(map[string]any{
		"ok":   resp.OK,
		"code": resp.Code,
		"hint": resp.Hint,
		"meta": meta,
	})
	if err != nil {
		return "", false
	}
	return string(header) + "\n" + compact, true
}
