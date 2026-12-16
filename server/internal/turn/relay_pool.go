package turn

import (
	"errors"
	"log/slog"
	"net"
	"net/netip"
	"sync"
	"sync/atomic"
	"time"

	pion "github.com/pion/turn/v5"
	"golang.org/x/time/rate"
)

// IsGlobalUnicast 还包括私网、共享地址、文档和基准测试网段。
var reservedIPv4 = []netip.Prefix{
	netip.MustParsePrefix("0.0.0.0/8"), netip.MustParsePrefix("100.64.0.0/10"),
	netip.MustParsePrefix("192.0.0.0/24"), netip.MustParsePrefix("192.0.2.0/24"),
	netip.MustParsePrefix("192.88.99.0/24"), netip.MustParsePrefix("198.18.0.0/15"),
	netip.MustParsePrefix("198.51.100.0/24"), netip.MustParsePrefix("203.0.113.0/24"),
	netip.MustParsePrefix("240.0.0.0/4"),
}

func publicIPv4(ip netip.Addr) bool {
	if !ip.Is4() || !ip.IsGlobalUnicast() || ip.IsPrivate() {
		return false
	}
	for _, prefix := range reservedIPv4 {
		if prefix.Contains(ip) {
			return false
		}
	}
	return true
}

func (p *relayPool) allowPeer(_ net.Addr, peer net.IP) bool {
	if p.singlePort {
		return allowVirtualPeer(peer)
	}
	ip, ok := netip.AddrFromSlice(peer)
	return ok && publicIPv4(ip.Unmap())
}

type sessionBudget struct {
	mu    sync.Mutex // 同一会话的所有中继端口共用一次检查和扣费。
	limit *rate.Limiter
	refs  int // 由 relayPool.mu 保护。
}

type relayPool struct {
	publicIP              net.IP
	ports                 []uint16
	singlePort            bool
	maxAllocations        int
	maxSessionAllocations int
	logger                *slog.Logger
	total                 *rate.Limiter
	sessionMbps           int

	mu          sync.Mutex
	nextVirtual int
	active      map[int]*relayConn
	sessions    map[string]*sessionBudget
	lastWarning time.Time
}

func bandwidth(mbps int) *rate.Limiter {
	return rate.NewLimiter(rate.Limit(mbps)*125000, 64*1024)
}

func newRelayPool(ip netip.Addr, cfg EmbeddedConfig, logger *slog.Logger) *relayPool {
	return &relayPool{
		publicIP: ip.AsSlice(), ports: cfg.RelayPorts, singlePort: cfg.SinglePort, logger: logger,
		maxAllocations: cfg.MaxAllocations, maxSessionAllocations: cfg.MaxSessionAllocations,
		total: bandwidth(cfg.MaxBandwidthMbps), sessionMbps: cfg.MaxSessionBandwidthMbps,
		active: make(map[int]*relayConn), sessions: make(map[string]*sessionBudget),
	}
}

// 配置在创建池之前已校验。UDP 和 TCP 入口共享同一个中继池。
func (p *relayPool) Validate() error { return nil }

var errAllocationQuota = errors.New("TURN allocation quota exceeded")

func (p *relayPool) quotaExceeded(scope string, active, limit int) error {
	if time.Since(p.lastWarning) >= 5*time.Second {
		p.lastWarning = time.Now()
		p.logger.Warn("TURN 中继分配已达上限", "scope", scope, "active", active, "limit", limit)
	}
	return errAllocationQuota
}

func (p *relayPool) AllocatePacketConn(req pion.AllocateListenerConfig) (net.PacketConn, net.Addr, error) {
	if req.Network != "udp4" && req.Network != "udp" {
		return nil, nil, net.UnknownNetworkError(req.Network)
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	budget := p.sessions[req.UserID]
	var socket net.PacketConn
	var addr *net.UDPAddr
	var err error
	capacity := len(p.ports)
	if p.singlePort {
		// 配额检查和登记共用池锁，在创建虚拟连接及其收包队列之前拒绝超额请求。
		capacity = p.maxAllocations
		if len(p.active) >= capacity {
			return nil, nil, p.quotaExceeded("global", len(p.active), capacity)
		}
		if budget != nil && budget.refs >= p.maxSessionAllocations {
			return nil, nil, p.quotaExceeded("session", budget.refs, p.maxSessionAllocations)
		}
		socket, addr, err = p.allocateVirtual(req.RequestedPort)
	} else {
		socket, addr, err = p.allocateUDP(req.RequestedPort)
	}
	if err != nil {
		if time.Since(p.lastWarning) >= 5*time.Second {
			p.lastWarning = time.Now()
			p.logger.Warn("TURN 无可用中继端口", "active", len(p.active), "capacity", capacity, "bind_error", err)
		}
		return nil, nil, err
	}
	if budget == nil {
		budget = &sessionBudget{limit: bandwidth(p.sessionMbps)}
		p.sessions[req.UserID] = budget
	}
	budget.refs++
	conn := &relayConn{PacketConn: socket, pool: p, port: addr.Port, user: req.UserID, budget: budget}
	p.active[addr.Port] = conn
	p.logger.Info("TURN relay allocated", "port", addr.Port, "active", len(p.active), "capacity", capacity)
	return conn, addr, nil
}

func (p *relayPool) allocateUDP(requested int) (net.PacketConn, *net.UDPAddr, error) {
	var bindErr error
	for _, candidate := range p.ports {
		port := int(candidate)
		if p.active[port] != nil || (requested != 0 && requested != port) {
			continue
		}
		udp, err := net.ListenUDP("udp4", &net.UDPAddr{Port: port})
		if err != nil {
			bindErr = err
			continue
		}
		return udp, &net.UDPAddr{IP: p.publicIP, Port: port}, nil
	}
	if bindErr != nil {
		return nil, nil, bindErr
	}
	return nil, nil, errors.New("no available TURN relay port")
}

// TCP 仅用于客户端到 TURN 的连接；WebRTC 对等端仍使用 UDP。
func (*relayPool) AllocateListener(pion.AllocateListenerConfig) (net.Listener, net.Addr, error) {
	return nil, nil, net.ErrClosed
}

func (*relayPool) AllocateConn(pion.AllocateConnConfig) (net.Conn, error) {
	return nil, net.ErrClosed
}

type relayConn struct {
	net.PacketConn
	pool      *relayPool
	port      int
	user      string
	budget    *sessionBudget
	bytes     atomic.Int64
	dropped   atomic.Int64
	closeOnce sync.Once
	closeErr  error
}

func (c *relayConn) consume(n int) bool {
	c.budget.mu.Lock()
	defer c.budget.mu.Unlock()
	// 同一时刻预查和扣减，期间没有其他端口能消耗会话额度。
	now := time.Now()
	if c.budget.limit.TokensAt(now) < float64(n) || !c.pool.total.AllowN(now, n) {
		c.dropped.Add(1)
		return false
	}
	return c.budget.limit.AllowN(now, n)
}

func (c *relayConn) activePeer(port int) bool {
	c.pool.mu.Lock()
	defer c.pool.mu.Unlock()
	return port != c.port && c.pool.active[port] != nil
}

// 双方都分配到本机中继时，直接经回环转发，不要求 VPS 提供 NAT 回流。
// 只允许投递到池内正在使用的另一端口，不把公网地址当作任意本地服务入口。
func (c *relayConn) WriteTo(data []byte, addr net.Addr) (int, error) {
	peer, ok := addr.(*net.UDPAddr)
	if !ok || !c.pool.allowPeer(nil, peer.IP) {
		return len(data), nil
	}
	if peer.IP.Equal(c.pool.publicIP) {
		if !c.activePeer(peer.Port) {
			return len(data), nil
		}
		addr = &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: peer.Port}
	}
	if !c.consume(len(data)) {
		return len(data), nil
	}
	n, err := c.PacketConn.WriteTo(data, addr)
	c.bytes.Add(int64(n))
	return n, err
}

func (c *relayConn) ReadFrom(data []byte) (int, net.Addr, error) {
	for {
		n, addr, err := c.PacketConn.ReadFrom(data)
		if err != nil {
			return 0, nil, err
		}
		peer := addr.(*net.UDPAddr)
		if peer.IP.IsLoopback() && c.activePeer(peer.Port) {
			addr = &net.UDPAddr{IP: c.pool.publicIP, Port: peer.Port}
		} else if !c.pool.allowPeer(nil, peer.IP) {
			continue
		}
		if c.consume(n) {
			c.bytes.Add(int64(n))
			return n, addr, nil
		}
	}
}

func (c *relayConn) Close() error {
	c.closeOnce.Do(func() {
		p := c.pool
		p.mu.Lock()
		defer p.mu.Unlock()
		c.closeErr = c.PacketConn.Close()
		delete(p.active, c.port)
		budget := p.sessions[c.user]
		budget.refs--
		if budget.refs == 0 {
			delete(p.sessions, c.user)
		}
		p.logger.Info("TURN relay released", "port", c.port, "active", len(p.active),
			"bytes", c.bytes.Load(), "rate_drops", c.dropped.Load())
	})
	return c.closeErr
}
