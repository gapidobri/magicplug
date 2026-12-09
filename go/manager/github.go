package main

import (
	"archive/zip"
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"regexp"
	goruntime "runtime"
	"strings"
	"time"
)

// GitHub access: only public REST endpoints, unauthenticated unless GITHUB_TOKEN is set (raises the
// rate limit). No user data is sent; the User-Agent is generic.
const (
	userAgent      = "MagicQ-Plugin-Manager"
	maxDownload    = 200 << 20 // plugin zip
	maxUnpacked    = 500 << 20
	maxZipEntries  = 5000
	requestTimeout = 60 * time.Second
)

func githubAPI() string {
	if u := os.Getenv("MAGICPLUG_GITHUB_API"); u != "" { // tests
		return strings.TrimRight(u, "/")
	}
	return "https://api.github.com"
}

var httpClient = &http.Client{Timeout: requestTimeout}

type ghRelease struct {
	TagName     string    `json:"tag_name"`
	Name        string    `json:"name"`
	Body        string    `json:"body"`
	HTMLURL     string    `json:"html_url"`
	PublishedAt time.Time `json:"published_at"`
	Assets      []ghAsset `json:"assets"`
}

type ghAsset struct {
	Name string `json:"name"`
	Size int64  `json:"size"`
	URL  string `json:"browser_download_url"`
}

type ghRepo struct {
	FullName    string `json:"full_name"`
	Description string `json:"description"`
	HTMLURL     string `json:"html_url"`
	Stars       int    `json:"stargazers_count"`
	Archived    bool   `json:"archived"`
	License     *struct {
		SPDX string `json:"spdx_id"`
	} `json:"license"`
}

var (
	repoPart = regexp.MustCompile(`^[A-Za-z0-9](?:[A-Za-z0-9._-]{0,99})$`)
)

// parseRepo accepts "owner/repo", "github.com/owner/repo", "https://github.com/owner/repo(.git)(/...)".
func parseRepo(s string) (string, error) {
	s = strings.TrimSpace(s)
	for _, p := range []string{"https://", "http://", "www.", "github.com/"} {
		s = strings.TrimPrefix(s, p)
	}
	parts := strings.Split(strings.Trim(s, "/"), "/")
	if len(parts) < 2 {
		return "", errors.New("enter a GitHub repository as owner/name, e.g. someone/magicq-plugin")
	}
	owner, name := parts[0], strings.TrimSuffix(parts[1], ".git")
	if !repoPart.MatchString(owner) || !repoPart.MatchString(name) {
		return "", fmt.Errorf("%q is not a GitHub repository name", s)
	}
	return owner + "/" + name, nil
}

func ghGet(ctx context.Context, apiPath string, dst any) error {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, githubAPI()+apiPath, nil)
	if err != nil {
		return err
	}
	req.Header.Set("User-Agent", userAgent)
	req.Header.Set("Accept", "application/vnd.github+json")
	if t := os.Getenv("GITHUB_TOKEN"); t != "" {
		req.Header.Set("Authorization", "Bearer "+t)
	}
	resp, err := httpClient.Do(req)
	if err != nil {
		return fmt.Errorf("cannot reach GitHub: %w", err)
	}
	defer resp.Body.Close()
	switch {
	case resp.StatusCode == http.StatusNotFound:
		return errNotFound
	case resp.StatusCode == http.StatusForbidden || resp.StatusCode == http.StatusTooManyRequests:
		return errors.New("GitHub rate limit reached; try again in a while")
	case resp.StatusCode != http.StatusOK:
		return fmt.Errorf("GitHub answered %s", resp.Status)
	}
	return json.NewDecoder(io.LimitReader(resp.Body, 10<<20)).Decode(dst)
}

var errNotFound = errors.New("not found")

func latestRelease(ctx context.Context, repo string) (ghRelease, ghRepo, error) {
	var info ghRepo
	if err := ghGet(ctx, "/repos/"+repo, &info); err != nil {
		if errors.Is(err, errNotFound) {
			return ghRelease{}, info, fmt.Errorf("repository %s not found (or private)", repo)
		}
		return ghRelease{}, info, err
	}
	var rel ghRelease
	if err := ghGet(ctx, "/repos/"+repo+"/releases/latest", &rel); err != nil {
		if errors.Is(err, errNotFound) {
			return rel, info, fmt.Errorf("%s has no published release", repo)
		}
		return rel, info, err
	}
	return rel, info, nil
}

func download(ctx context.Context, url string, limit int64) ([]byte, error) {
	if !strings.HasPrefix(url, "https://") && !strings.HasPrefix(url, githubAPI()) {
		return nil, fmt.Errorf("refusing non-https download %s", url)
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("User-Agent", userAgent)
	resp, err := httpClient.Do(req)
	if err != nil {
		return nil, fmt.Errorf("download: %w", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("download %s: %s", path.Base(url), resp.Status)
	}
	b, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	if err != nil {
		return nil, err
	}
	if int64(len(b)) > limit {
		return nil, fmt.Errorf("%s is larger than %d MB", path.Base(url), limit>>20)
	}
	return b, nil
}

// pickAsset chooses the macOS plugin zip: universal first, then this Mac's architecture, then any
// zip that says darwin/macos.
func pickAsset(assets []ghAsset) (ghAsset, bool) {
	arch := goruntime.GOARCH // arm64 / amd64
	alt := map[string]string{"amd64": "x86_64"}[arch]
	score := func(name string) int {
		n := strings.ToLower(name)
		if !strings.HasSuffix(n, ".zip") {
			return 0
		}
		mac := strings.Contains(n, "darwin") || strings.Contains(n, "macos")
		switch {
		case mac && strings.Contains(n, "universal"):
			return 4
		case mac && (strings.Contains(n, arch) || (alt != "" && strings.Contains(n, alt))):
			return 3
		case mac && !strings.Contains(n, "arm64") && !strings.Contains(n, "amd64") && !strings.Contains(n, "x86_64"):
			return 2
		}
		return 0
	}
	best, bestScore := ghAsset{}, 0
	for _, a := range assets {
		if s := score(a.Name); s > bestScore {
			best, bestScore = a, s
		}
	}
	return best, bestScore > 0
}

// checksumFor finds the asset's SHA-256 in a SHA256SUMS / checksums.txt / <asset>.sha256 file.
func checksumFor(ctx context.Context, assets []ghAsset, assetName string) (string, bool, error) {
	for _, a := range assets {
		n := strings.ToLower(a.Name)
		if n != "sha256sums" && n != "sha256sums.txt" && n != "checksums.txt" && n != strings.ToLower(assetName)+".sha256" {
			continue
		}
		b, err := download(ctx, a.URL, 1<<20)
		if err != nil {
			return "", false, err
		}
		sc := bufio.NewScanner(bytes.NewReader(b))
		for sc.Scan() {
			f := strings.Fields(sc.Text())
			if len(f) == 1 && strings.HasSuffix(n, ".sha256") {
				return strings.ToLower(f[0]), true, nil
			}
			if len(f) >= 2 && strings.TrimPrefix(f[len(f)-1], "*") == assetName {
				return strings.ToLower(f[0]), true, nil
			}
		}
		return "", false, fmt.Errorf("%s does not list %s", a.Name, assetName)
	}
	return "", false, nil
}

// unzipPlugin extracts a plugin zip into dest (which must not exist). Rejects absolute paths, "..",
// links and oversized archives. A single top-level folder holding manifest.json is stripped.
func unzipPlugin(data []byte, dest string) error {
	zr, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		return fmt.Errorf("not a zip file: %w", err)
	}
	if len(zr.File) > maxZipEntries {
		return errors.New("zip has too many files")
	}
	// manifest.json at the top, or inside exactly one top-level folder ("apcmini/manifest.json").
	prefix, found := "", false
	for _, f := range zr.File {
		if f.Name == "manifest.json" {
			prefix, found = "", true
			break
		}
		if dir, file := path.Split(f.Name); file == "manifest.json" && strings.Count(dir, "/") == 1 && !strings.HasPrefix(dir, "__MACOSX") {
			prefix, found = dir, true
		}
	}
	if !found {
		return errors.New("the zip has no manifest.json (at the top or in one folder)")
	}
	var total uint64
	for _, f := range zr.File {
		name := f.Name
		if strings.HasPrefix(name, "__MACOSX/") || path.Base(name) == ".DS_Store" {
			continue
		}
		if prefix != "" {
			if !strings.HasPrefix(name, prefix) {
				continue
			}
			name = strings.TrimPrefix(name, prefix)
		}
		if name == "" {
			continue
		}
		clean := path.Clean(name)
		if path.IsAbs(name) || clean == ".." || strings.HasPrefix(clean, "../") || strings.Contains(name, "\\") {
			return fmt.Errorf("unsafe path in zip: %s", f.Name)
		}
		mode := f.Mode()
		if mode&os.ModeSymlink != 0 || (mode&os.ModeType != 0 && !mode.IsDir()) {
			return fmt.Errorf("zip contains a link or special file: %s", f.Name)
		}
		target := filepath.Join(dest, filepath.FromSlash(clean))
		if f.FileInfo().IsDir() {
			if err := os.MkdirAll(target, 0o755); err != nil {
				return err
			}
			continue
		}
		total += f.UncompressedSize64
		if total > maxUnpacked {
			return errors.New("zip unpacks to more than 500 MB")
		}
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		perm := os.FileMode(0o644)
		if mode.Perm()&0o111 != 0 {
			perm = 0o755
		}
		rc, err := f.Open()
		if err != nil {
			return err
		}
		out, err := os.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_EXCL, perm)
		if err == nil {
			_, err = io.Copy(out, io.LimitReader(rc, int64(maxUnpacked)))
			if cerr := out.Close(); err == nil {
				err = cerr
			}
		}
		rc.Close()
		if err != nil {
			return err
		}
	}
	return nil
}
