package turn

import (
	"bytes"
	"errors"
	"net"
	"time"
)

const (
	firstVirtualPort = 49152
	virtualPortSpan  = 65536 - firstVirtualPort
	virtualPortCount = virtualPortSpan / 256 * 254
)

// 端口的低字节也是虚拟 IP 的末段，跳过每个 /24 的 .0 和 .255。
func validVirtualPort(port int) bool {
	return port >= firstVirtualPort && port <= 65535 && byte(port) != 0 && byte(port) != 255
}

// TURN 按 IP 授权。为每个虚拟端口分配不同的保留地址，避免一个许可覆盖整个池。
// 这些地址仅用于双方的 ICE 候选和进程内寻址，不向操作系统绑定或发包。
func allowVirtualPeer(peer net.IP) bool {
	ip := peer.To4()
	return ip != nil && ip[0] == 198 && ip[1] == 19 && validVirtualPort(int(ip[2])<<8|int(ip[3]))
}

type virtualPacket struct {
	from *net.UDPAddr
	data []byte
}

type virtualConn struct {
	pool  *relayPool
	addr  *net.UDPAddr
	inbox chan virtualPacket
	done  chan struct{}
}

// 调用方持有池锁。轮转分配，避免刚释放的地址立即被新连接复用。
func (p *relayPool) allocateVirtual(port int) (net.PacketConn, *net.UDPAddr, error) {
	if port == 0 {
		for range virtualPortSpan {
			port = firstVirtualPort + p.nextVirtual
			p.nextVirtual = (p.nextVirtual + 1) % virtualPortSpan
			if validVirtualPort(port) && p.active[port] == nil {
				break
			}
		}
	}
	if !validVirtualPort(port) || p.active[port] != nil {
		return nil, nil, errors.New("no available virtual TURN relay port")
	}
	addr := &net.UDPAddr{IP: net.IPv4(198, 19, byte(port>>8), byte(port)), Port: port}
	conn := &virtualConn{pool: p, addr: addr, inbox: make(chan virtualPacket, 64), done: make(chan struct{})}
	return conn, addr, nil
}

func (c *virtualConn) WriteTo(data []byte, addr net.Addr) (int, error) {
	peer := addr.(*net.UDPAddr)
	p := c.pool
	p.mu.Lock()
	defer p.mu.Unlock()
	src := p.active[c.addr.Port]
	if src == nil || src.PacketConn != c {
		return 0, net.ErrClosed
	}
	dst := p.active[peer.Port]
	if dst == nil || dst == src {
		return len(data), nil
	}
	target := dst.PacketConn.(*virtualConn)
	if !target.addr.IP.Equal(peer.IP) {
		return len(data), nil
	}
	// Pion 会复用收包缓冲。复制后非阻塞投递，慢连接不能阻塞整个 TURN 入口。
	select {
	case target.inbox <- virtualPacket{from: c.addr, data: bytes.Clone(data)}:
	default:
	}
	return len(data), nil
}

func (c *virtualConn) ReadFrom(data []byte) (int, net.Addr, error) {
	select {
	case <-c.done:
		return 0, nil, net.ErrClosed
	case packet := <-c.inbox:
		return copy(data, packet.data), packet.from, nil
	}
}

// relayConn.Close 在池锁内执行一次，同时移除该地址。
func (c *virtualConn) Close() error {
	close(c.done)
	return nil
}

func (c *virtualConn) LocalAddr() net.Addr { return c.addr }

// Pion 的 UDP 中继通过 Close 结束阻塞读取。
func (*virtualConn) SetDeadline(time.Time) error      { return errors.ErrUnsupported }
func (*virtualConn) SetReadDeadline(time.Time) error  { return errors.ErrUnsupported }
func (*virtualConn) SetWriteDeadline(time.Time) error { return errors.ErrUnsupported }
