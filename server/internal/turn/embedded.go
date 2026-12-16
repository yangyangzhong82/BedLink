package turn

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"log/slog"
	"net"
	"net/netip"
	"os"
	"strings"
	"time"

	"github.com/pion/logging"
	pion "github.com/pion/turn/v5"
)

const (
	DefaultMaxAllocations        = 256
	DefaultMaxSessionAllocations = 16
)

// NAT 映射必须保留 UDP 端口号。中继端口可以不连续。
type EmbeddedConfig struct {
	Enabled                 bool     `json:"enabled"`
	PublicHost              string   `json:"publicHost"`
	ListenPort              uint16   `json:"listenPort"`
	SinglePort              bool     `json:"singlePort"`
	RelayPorts              []uint16 `json:"relayPorts,omitzero"`
	TCP                     bool     `json:"tcp"`
	MaxAllocations          int      `json:"maxAllocations"`
	MaxSessionAllocations   int      `json:"maxSessionAllocations"`
	MaxBandwidthMbps        int      `json:"maxBandwidthMbps"`
	MaxSessionBandwidthMbps int      `json:"maxSessionBandwidthMbps"`
}

func (c *EmbeddedConfig) validate() error {
	if c.PublicHost == "" || c.ListenPort == 0 {
		return errors.New("embeddedTurn 需要 publicHost 和 listenPort")
	}
	if c.SinglePort {
		c.RelayPorts = nil
		if c.MaxAllocations == 0 {
			c.MaxAllocations = DefaultMaxAllocations
		}
		if c.MaxSessionAllocations == 0 {
			c.MaxSessionAllocations = min(DefaultMaxSessionAllocations, c.MaxAllocations)
		}
		if c.MaxSessionAllocations < 1 || c.MaxSessionAllocations > c.MaxAllocations || c.MaxAllocations > virtualPortCount {
			return fmt.Errorf("单端口分配配额须满足 1 ≤ maxSessionAllocations ≤ maxAllocations ≤ %d", virtualPortCount)
		}
	} else if len(c.RelayPorts) == 0 {
		return errors.New("多端口模式需要至少一个 relayPorts 端口")
	}
	seen := map[uint16]bool{c.ListenPort: true}
	for _, port := range c.RelayPorts {
		if port == 0 || seen[port] {
			return fmt.Errorf("relayPorts 端口无效、重复或与监听端口冲突：%d", port)
		}
		seen[port] = true
	}
	if c.MaxBandwidthMbps == 0 {
		c.MaxBandwidthMbps = 25
	}
	if c.MaxSessionBandwidthMbps == 0 {
		c.MaxSessionBandwidthMbps = min(5, c.MaxBandwidthMbps)
	}
	if c.MaxBandwidthMbps < 1 || c.MaxBandwidthMbps > 100000 || c.MaxSessionBandwidthMbps < 1 || c.MaxSessionBandwidthMbps > c.MaxBandwidthMbps {
		return errors.New("带宽限制须满足 1 ≤ maxSessionBandwidthMbps ≤ maxBandwidthMbps ≤ 100000")
	}
	return nil
}

func resolvePublicIPv4(host string) (netip.Addr, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	ips, err := net.DefaultResolver.LookupNetIP(ctx, "ip4", host)
	if err != nil {
		return netip.Addr{}, fmt.Errorf("无法解析 TURN 公网地址：%w", err)
	}
	if len(ips) != 1 || !publicIPv4(ips[0].Unmap()) {
		return netip.Addr{}, errors.New("publicHost 必须指向唯一的公网 IPv4，请检查域名或直接填写公网 IP")
	}
	return ips[0].Unmap(), nil
}

// 密钥仅供同进程的大厅签发器和 TURN 验证器使用，不写入客户端配置或日志。
func embeddedSecret(path string) (string, error) {
	data, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		var key [32]byte
		if _, err := rand.Read(key[:]); err != nil {
			return "", err
		}
		secret := hex.EncodeToString(key[:])
		file, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		if err != nil {
			return "", err
		}
		_, writeErr := file.WriteString(secret + "\n")
		return secret, errors.Join(writeErr, file.Close())
	}
	if err != nil {
		return "", err
	}
	secret := strings.TrimSpace(string(data))
	if key, err := hex.DecodeString(secret); err != nil || len(key) != 32 {
		return "", fmt.Errorf("内置 TURN 密钥文件 %s 格式错误", path)
	}
	return secret, nil
}

func StartEmbedded(cfg EmbeddedConfig, configPath string, logger *slog.Logger) (*pion.Server, Config, error) {
	if err := cfg.validate(); err != nil {
		return nil, Config{}, err
	}
	ip, err := resolvePublicIPv4(cfg.PublicHost)
	if err != nil {
		return nil, Config{}, err
	}
	secret, err := embeddedSecret(configPath + ".turn.key")
	if err != nil {
		return nil, Config{}, err
	}
	pool := newRelayPool(ip, cfg, logger)
	listen := fmt.Sprintf("0.0.0.0:%d", cfg.ListenPort)
	udp, err := net.ListenPacket("udp4", listen)
	if err != nil {
		return nil, Config{}, err
	}
	// 内置服务只记录汇总数据，避免第三方库将凭据或客户端地址写入日志。
	logs := &logging.DefaultLoggerFactory{DefaultLogLevel: logging.LogLevelDisabled}
	server := pion.ServerConfig{
		Realm:         "bedlink",
		LoggerFactory: logs,
		AuthHandler:   pion.LongTermTURNRESTAuthHandler(secret, logs.NewLogger("turn-auth")),
		PacketConnConfigs: []pion.PacketConnConfig{{
			PacketConn: udp, RelayAddressGenerator: pool, PermissionHandler: pool.allowPeer,
		}},
	}
	base := fmt.Sprintf("turn:%s:%d?transport=", ip, cfg.ListenPort)
	local := Config{URLs: []string{base + "udp"}, StaticAuthSecret: secret}
	var tcp net.Listener
	if cfg.TCP {
		tcp, err = net.Listen("tcp4", listen)
		if err != nil {
			udp.Close()
			return nil, Config{}, err
		}
		server.ListenerConfigs = []pion.ListenerConfig{{
			Listener: tcp, RelayAddressGenerator: pool, PermissionHandler: pool.allowPeer,
		}}
		local.URLs = append(local.URLs, base+"tcp")
	}
	s, err := pion.NewServer(server)
	if err != nil {
		udp.Close()
		if tcp != nil {
			tcp.Close()
		}
		return nil, Config{}, err
	}
	logger.Info("embedded TURN listening", "public_ip", ip.String(), "port", cfg.ListenPort,
		"tcp", cfg.TCP, "single_port", cfg.SinglePort, "relay_ports", cfg.RelayPorts,
		"mbps", cfg.MaxBandwidthMbps, "session_mbps", cfg.MaxSessionBandwidthMbps)
	if !cfg.SinglePort && len(cfg.RelayPorts) < 2 {
		logger.Warn("仅有一个 UDP 中继端口，无法同时为房主与客机分配中继")
	}
	return s, local, nil
}
