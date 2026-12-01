package platformclient

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"strings"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/protocol"
)

// handleDownloadFile 解析工具参数，从设备下载文件并保存到本地。
// 平台以事件形式流式返回 base64 分块；收到对应的最终响应后，再将数据原子地写入本地文件。
func (c *Client) handleDownloadFile(ctx context.Context, arguments json.RawMessage) (any, error) {
	var input struct {
		SessionID       string `json:"session_id"`
		RemotePath      string `json:"remote_path"`
		DestinationPath string `json:"destination_path"`
	}
	if err := json.Unmarshal(arguments, &input); err != nil {
		return nil, &agenttools.Error{Code: "INVALID_ARGUMENT", Message: "invalid arguments"}
	}
	if strings.TrimSpace(input.RemotePath) == "" || len(input.RemotePath) > 4096 {
		return nil, &agenttools.Error{Code: "INVALID_ARGUMENT", Message: "remote_path is required and bounded"}
	}
	destination := strings.TrimSpace(input.DestinationPath)
	if destination != "" {
		if !filepath.IsAbs(destination) {
			return nil, &agenttools.Error{Code: "INVALID_ARGUMENT", Message: "destination_path must be absolute"}
		}
		if _, err := os.Lstat(destination); err == nil {
			return nil, &agenttools.Error{Code: "LOCAL_PATH_EXISTS", Message: "destination_path already exists; refusing to overwrite"}
		} else if !errors.Is(err, os.ErrNotExist) {
			return nil, &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not inspect destination_path"}
		}
	} else {
		downloadDirectory, err := defaultDownloadDir()
		if err != nil {
			return nil, &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not determine a local download directory"}
		}
		destination = filepath.Join(downloadDirectory, fmt.Sprintf("%d-%s", time.Now().UnixNano(), sanitizeRemoteFileName(input.RemotePath)))
		if _, err := os.Lstat(destination); err == nil {
			return nil, &agenttools.Error{Code: "LOCAL_PATH_EXISTS", Message: "generated download path already exists; retry"}
		} else if !errors.Is(err, os.ErrNotExist) {
			return nil, &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not inspect the download directory"}
		}
	}

	result, err := c.collectDownload(ctx, input.SessionID, input.RemotePath, c.fileTransferTimeout())
	if err != nil {
		return nil, err
	}
	fileName := result.fileName
	if fileName == "" {
		fileName = sanitizeRemoteFileName(input.RemotePath)
	}

	checksum := sha256.New()
	var receivedBytes int64
	for _, chunk := range result.chunks {
		receivedBytes += int64(len(chunk))
	}
	if err := saveDownloadAtomically(destination, result.chunks, checksum); err != nil {
		return nil, err
	}
	localSHA256 := hex.EncodeToString(checksum.Sum(nil))
	if result.remoteSHA256 != "" && result.remoteSHA256 != localSHA256 {
		_ = os.Remove(destination)
		return nil, &agenttools.Error{Code: "FILE_INTEGRITY_FAILED", Message: "file checksum does not match the device result"}
	}
	return map[string]any{
		"session_id":  input.SessionID,
		"request_id":  result.requestID,
		"remote_path": input.RemotePath,
		"file_name":   fileName,
		"local_path":  destination,
		"size":        receivedBytes,
		"sha256":      localSHA256,
		"status":      result.status,
	}, nil
}

// collectedDownload 是一次下载的终态分块与元数据。
type collectedDownload struct {
	requestID    string
	fileName     string
	status       string
	remoteSHA256 string
	chunks       [][]byte
	totalBytes   int64
}

// collectDownload 复用文件下载协议（request -> file_chunk -> file_download_result），
// 但只把分块留在内存里：调用方要么写文件（download_file），要么直接拿走字节（截屏）。
// 每次结束都会删除请求缓存，避免大分块在长驻进程里无限累积。
func (c *Client) collectDownload(ctx context.Context, sessionID, remotePath string, timeout time.Duration) (collectedDownload, error) {
	requestID := randomID()
	defer func() {
		c.cacheMu.Lock()
		delete(c.cachedDownloads, requestID)
		c.cacheMu.Unlock()
	}()
	response, err := c.sendRequestWithTimeout(ctx, protocol.Message{
		Type: protocol.TypeDownloadFile, SessionID: sessionID, RequestID: requestID, RemotePath: remotePath,
	}, func(message protocol.Message) bool {
		return message.Type == protocol.TypeFileDownloadResult && message.RequestID == requestID
	}, timeout)
	if err != nil {
		return collectedDownload{}, err
	}

	c.cacheMu.Lock()
	download := c.getOrCreateDownloadCache(sessionID, requestID)
	result := collectedDownload{
		requestID:    requestID,
		fileName:     download.fileName,
		status:       download.status,
		remoteSHA256: strings.ToLower(strings.TrimSpace(download.fileSHA256)),
		chunks:       append([][]byte(nil), download.chunks...),
		totalBytes:   download.totalBytes,
	}
	resultKnown := download.resultKnown
	c.cacheMu.Unlock()

	if result.status != string(protocol.TaskSucceeded) || !resultKnown {
		if response.Code != "" {
			return result, &agenttools.Error{Code: response.Code, Message: response.Message}
		}
		return result, &agenttools.Error{Code: "FILE_DOWNLOAD_FAILED", Message: "file download did not complete successfully (status " + result.status + ")"}
	}
	if response.FileSize > 0 && response.FileSize != result.totalBytes {
		return result, &agenttools.Error{Code: "FILE_INTEGRITY_FAILED", Message: "received file size does not match the device result"}
	}
	return result, nil
}

// DownloadBytes 实现 agenttools.BinaryDownloader：截屏字节直接在内存里返回，
// 不创建本地临时文件、不 fsync、不原子改名，也不把文件写盘的固定开销带进截图时延。
func (c *Client) DownloadBytes(ctx context.Context, sessionID, remotePath string) ([]byte, error) {
	result, err := c.collectDownload(ctx, sessionID, remotePath, c.fileTransferTimeout())
	if err != nil {
		return nil, err
	}
	data := bytes.Join(result.chunks, nil)
	if result.remoteSHA256 != "" {
		sum := sha256.Sum256(data)
		if hex.EncodeToString(sum[:]) != result.remoteSHA256 {
			return nil, &agenttools.Error{Code: "FILE_INTEGRITY_FAILED", Message: "screenshot bytes do not match the device checksum"}
		}
	}
	return data, nil
}

// saveDownloadAtomically 将分块写入同目录临时文件，完成同步后再原子替换为目标文件。
func saveDownloadAtomically(destination string, chunks [][]byte, checksum io.Writer) error {
	destinationDirectory := filepath.Dir(destination)
	if err := os.MkdirAll(destinationDirectory, 0o700); err != nil {
		return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not create the download directory"}
	}
	temporaryFile, err := os.CreateTemp(destinationDirectory, ".yiuk-download-*")
	if err != nil {
		return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not create a temporary download file"}
	}
	temporaryPath := temporaryFile.Name()
	cleanup := func() {
		_ = temporaryFile.Close()
		_ = os.Remove(temporaryPath)
	}
	for _, chunk := range chunks {
		if _, err := temporaryFile.Write(chunk); err != nil {
			cleanup()
			return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not write the downloaded file"}
		}
		if _, err := checksum.Write(chunk); err != nil {
			cleanup()
			return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not hash the downloaded file"}
		}
	}
	if err := temporaryFile.Sync(); err != nil {
		cleanup()
		return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not flush the downloaded file"}
	}
	if err := temporaryFile.Close(); err != nil {
		_ = os.Remove(temporaryPath)
		return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not close the downloaded file"}
	}
	if err := os.Rename(temporaryPath, destination); err != nil {
		_ = os.Remove(temporaryPath)
		return &agenttools.Error{Code: "LOCAL_WRITE_FAILED", Message: "could not move the downloaded file into place"}
	}
	return nil
}

// sanitizeRemoteFileName 从远端路径提取适合作为本地文件名的部分，并替换非法字符。
func sanitizeRemoteFileName(remotePath string) string {
	fileName := path.Base(strings.ReplaceAll(remotePath, "\\", "/"))
	fileName = strings.Map(func(character rune) rune {
		if character < 32 || strings.ContainsRune(`<>:"/\|?*`, character) {
			return '_'
		}
		return character
	}, fileName)
	fileName = strings.TrimSpace(strings.Trim(fileName, "."))
	if fileName == "" {
		return "download.bin"
	}
	if len(fileName) > 160 {
		fileName = fileName[:160]
	}
	return fileName
}

// fileTransferTimeout 限制一次完整文件传输（下载或上传）的最长时间
func (c *Client) fileTransferTimeout() time.Duration {
	timeout := time.Duration(c.config.TimeoutSeconds) * time.Second
	if timeout < 5*time.Minute {
		timeout = 5 * time.Minute
	}
	return timeout
}
