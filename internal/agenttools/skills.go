package agenttools

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
)

// SkillStatus tracks the lifecycle of a reusable natural-language app procedure
// (inspired by dsh-Go's skill lifecycle: pending -> trial -> trusted -> disabled).
type SkillStatus string

const (
	SkillPending  SkillStatus = "pending"
	SkillTrial    SkillStatus = "trial"
	SkillTrusted  SkillStatus = "trusted"
	SkillDisabled SkillStatus = "disabled"

	skillDisableFailureStreak = 2
)

// AppSkill represents a parameterized Markdown procedure (Entry / Steps / Pitfalls /
// Success criteria / When to hand off) bound to one or more Windows executable names.
type AppSkill struct {
	Name          string      `json:"name"`
	Display       string      `json:"display"`
	Description   string      `json:"description"`
	Apps          []string    `json:"apps"`
	Status        SkillStatus `json:"status"`
	Successes     int         `json:"successes"`
	FailureStreak int         `json:"failure_streak"`
	Body          string      `json:"body"`
	FilePath      string      `json:"file_path,omitempty"`
}

// SkillStore manages natural-language app skills on disk.
type SkillStore struct {
	mu     sync.Mutex
	dir    string
	skills map[string]*AppSkill
}

// NewSkillStore loads existing *.md skill files from dir (missing dir is not an error).
func NewSkillStore(dir string) (*SkillStore, error) {
	store := &SkillStore{
		dir:    dir,
		skills: map[string]*AppSkill{},
	}
	if dir == "" {
		return store, nil
	}
	entries, err := os.ReadDir(dir)
	if err != nil {
		if os.IsNotExist(err) {
			return store, nil
		}
		return nil, err
	}
	for _, entry := range entries {
		if entry.IsDir() || !strings.HasSuffix(strings.ToLower(entry.Name()), ".md") {
			continue
		}
		path := filepath.Join(dir, entry.Name())
		raw, err := os.ReadFile(path)
		if err != nil {
			continue
		}
		skill, err := ParseAppSkill(string(raw))
		if err != nil || skill.Name == "" {
			continue
		}
		skill.FilePath = path
		store.skills[skill.Name] = skill
	}
	return store, nil
}

// ParseAppSkill parses simple YAML-like frontmatter delimited by `---` lines.
func ParseAppSkill(raw string) (*AppSkill, error) {
	text := strings.ReplaceAll(raw, "\r\n", "\n")
	if !strings.HasPrefix(text, "---\n") {
		return nil, fmt.Errorf("skill missing frontmatter header")
	}
	rest := text[4:]
	end := strings.Index(rest, "\n---\n")
	if end < 0 {
		return nil, fmt.Errorf("skill missing closing frontmatter delimiter")
	}
	header := rest[:end]
	body := strings.TrimSpace(rest[end+5:])
	skill := &AppSkill{Status: SkillPending, Body: body}
	for _, line := range strings.Split(header, "\n") {
		line = strings.TrimSpace(line)
		if line == "" {
			continue
		}
		key, val, ok := strings.Cut(line, ":")
		if !ok {
			continue
		}
		key = strings.TrimSpace(key)
		val = strings.TrimSpace(val)
		switch key {
		case "name":
			skill.Name = val
		case "display":
			skill.Display = val
		case "description":
			skill.Description = val
		case "status":
			switch SkillStatus(val) {
			case SkillPending, SkillTrial, SkillTrusted, SkillDisabled:
				skill.Status = SkillStatus(val)
			}
		case "apps":
			val = strings.TrimPrefix(strings.TrimSuffix(val, "]"), "[")
			for _, app := range strings.Split(val, ",") {
				a := strings.ToLower(strings.TrimSpace(app))
				if a != "" {
					skill.Apps = append(skill.Apps, a)
				}
			}
		}
	}
	if skill.Name == "" {
		return nil, fmt.Errorf("skill missing name")
	}
	return skill, nil
}

// Save writes a skill to disk as Markdown with frontmatter.
func (s *SkillStore) Save(skill *AppSkill) error {
	if skill == nil || strings.TrimSpace(skill.Name) == "" {
		return fmt.Errorf("skill name is required")
	}
	if skill.Status == "" {
		skill.Status = SkillPending
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.dir != "" {
		if err := os.MkdirAll(s.dir, 0o755); err != nil {
			return err
		}
		var b strings.Builder
		fmt.Fprintf(&b, "---\nname: %s\n", skill.Name)
		if skill.Display != "" {
			fmt.Fprintf(&b, "display: %s\n", skill.Display)
		}
		if skill.Description != "" {
			fmt.Fprintf(&b, "description: %s\n", skill.Description)
		}
		fmt.Fprintf(&b, "apps: [%s]\n", strings.Join(skill.Apps, ", "))
		fmt.Fprintf(&b, "status: %s\n---\n\n%s\n", skill.Status, strings.TrimSpace(skill.Body))
		path := filepath.Join(s.dir, skill.Name+".md")
		if err := os.WriteFile(path, []byte(b.String()), 0o644); err != nil {
			return err
		}
		skill.FilePath = path
	}
	cp := *skill
	s.skills[skill.Name] = &cp
	return nil
}

// Accept transitions a pending skill to trial so it can be surfaced during tasks.
func (s *SkillStore) Accept(name string) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	skill, ok := s.skills[name]
	if !ok || skill.Status != SkillPending {
		return false
	}
	skill.Status = SkillTrial
	skill.FailureStreak = 0
	return true
}

// RecordOutcome updates skill lifecycle based on real execution inside the target app.
func (s *SkillStore) RecordOutcome(name string, succeeded bool) (SkillStatus, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	skill, ok := s.skills[name]
	if !ok || skill.Status == SkillPending || skill.Status == SkillDisabled {
		return "", false
	}
	if succeeded {
		skill.Successes++
		skill.FailureStreak = 0
		if skill.Status == SkillTrial {
			skill.Status = SkillTrusted
		}
	} else {
		skill.FailureStreak++
		if skill.FailureStreak >= skillDisableFailureStreak {
			skill.Status = SkillDisabled
		}
	}
	return skill.Status, true
}

// MatchForProcess returns active (trial/trusted) skill summaries matching processName.
func (s *SkillStore) MatchForProcess(processName string, maxItems int) []AppSkill {
	target := strings.ToLower(strings.TrimSpace(filepath.Base(strings.ReplaceAll(processName, "\\", "/"))))
	if target == "" {
		return nil
	}
	if maxItems <= 0 {
		maxItems = 5
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	var out []AppSkill
	for _, skill := range s.skills {
		if skill.Status != SkillTrial && skill.Status != SkillTrusted {
			continue
		}
		for _, app := range skill.Apps {
			if app == target {
				out = append(out, *skill)
				break
			}
		}
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Status != out[j].Status {
			return out[i].Status == SkillTrusted
		}
		return out[i].Name < out[j].Name
	})
	if len(out) > maxItems {
		out = out[:maxItems]
	}
	return out
}
