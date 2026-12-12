package lobby

import (
	"context"
	"crypto/rand"
	"encoding/json"
	"errors"
	"log/slog"
	"net"
	"net/http"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"bedlink/server/internal/turn"

	"github.com/gorilla/websocket"
)

const (
	heartbeat      = 5 * time.Second
	grantTTL       = 10 * time.Minute
	reservationTTL = 120 * time.Second
	maxSignal      = 64 * 1024

	shutdownReason = "server_shutdown"
)

type fields = map[string]any

type request struct {
	Type    string          `json:"type"`
	ReqID   string          `json:"reqId"`
	Payload json.RawMessage `json:"payload"`
}

type message struct {
	Type    string `json:"type"`
	ReqID   string `json:"reqId,omitempty"`
	Time    int64  `json:"ts"`
	Payload any    `json:"payload"`
}

type identity struct {
	NetworkID uint64 `json:"clientNetherNetId"`
	Name      string `json:"playerName"`
	Version   string `json:"mcVersion"`
	Protocol  int    `json:"protocolVersion"`
}

type client struct {
	identity
	sessionID  string
	conn       *websocket.Conn
	out        chan message
	done       chan struct{}
	once       sync.Once
	logger     *slog.Logger
	stopReason string
	room       *room
	lobbyRTT   *int64
	ice        []turn.ICEServer
	iceRefresh time.Time
}

func (c *client) stop(reason string) {
	c.once.Do(func() {
		c.stopReason = reason
		close(c.done)
		if reason == shutdownReason {
			c.conn.WriteControl(websocket.CloseMessage, websocket.FormatCloseMessage(websocket.CloseGoingAway, "Server shutting down"), time.Now().Add(time.Second))
		}
		c.conn.Close()
	})
}

// 每个连接只有一个写协程。队列满时断开慢客户端，避免阻塞整个大厅。
func (c *client) send(kind, reqID string, payload any) bool {
	select {
	case <-c.done:
		return false
	default:
	}
	select {
	case c.out <- message{kind, reqID, time.Now().UnixMilli(), payload}:
		return true
	default:
		c.stop("slow_client")
		return false
	}
}

func (c *client) fail(reqID, code, details string) {
	c.logger.Warn("request rejected", "network_id", c.NetworkID, "reason", code, "detail", details)
	c.send("error", reqID, fields{"code": code, "message": details})
}

func (c *client) writeLoop() {
	for {
		select {
		case <-c.done:
			return
		case msg := <-c.out:
			var err error
			if snapshot, ok := msg.Payload.(roomSnapshot); ok {
				err = c.writeSnapshot(msg, snapshot)
			} else {
				err = c.writeMessage(msg)
			}
			if err != nil {
				c.stop("write_error")
				return
			}
		}
	}
}

func (c *client) writeMessage(msg message) error {
	c.conn.SetWriteDeadline(time.Now().Add(heartbeat))
	return c.conn.WriteJSON(msg)
}

type Hub struct {
	mu             sync.Mutex
	peers          map[uint64]*client
	rooms          map[string]*room
	stun           []string
	ice            []turn.ICEServer
	turn           *turn.CredentialIssuer
	turnIssues     tokenBucket
	upgrader       websocket.Upgrader
	logger         *slog.Logger
	connections    sync.WaitGroup
	shutdown       context.Context
	cancelShutdown context.CancelFunc
}

type Options struct {
	AllowedOrigins []string
	Logger         *slog.Logger
}

func New(stun []string) *Hub {
	return NewWithTURN(stun, nil)
}

func NewWithTURN(stun []string, issuer *turn.CredentialIssuer) *Hub {
	h, _ := NewWithOptions(stun, issuer, Options{})
	return h
}

func NewWithOptions(stun []string, issuer *turn.CredentialIssuer, opts Options) (*Hub, error) {
	checkOrigin, err := originPolicy(opts.AllowedOrigins)
	if err != nil {
		return nil, err
	}
	if opts.Logger == nil {
		opts.Logger = slog.Default()
	}
	ice := []turn.ICEServer{}
	for _, url := range stun {
		ice = append(ice, turn.ICEServer{URLs: []string{url}})
	}
	shutdown, cancel := context.WithCancel(context.Background())
	return &Hub{
		peers: make(map[uint64]*client), rooms: make(map[string]*room), stun: stun, ice: ice, turn: issuer,
		upgrader: websocket.Upgrader{HandshakeTimeout: heartbeat, CheckOrigin: checkOrigin}, logger: opts.Logger,
		shutdown: shutdown, cancelShutdown: cancel,
	}, nil
}

func (h *Hub) Counts() (online, rooms int) {
	h.mu.Lock()
	defer h.mu.Unlock()
	return len(h.peers), len(h.rooms)
}

func (h *Hub) ShuttingDown() bool {
	return h.shutdown.Err() != nil
}

// Shutdown 拒绝新连接，返回在现有连接完成清理后关闭的通道。
func (h *Hub) Shutdown() <-chan struct{} {
	h.mu.Lock()
	h.cancelShutdown()
	h.mu.Unlock()
	done := make(chan struct{})
	go func() {
		h.connections.Wait()
		close(done)
	}()
	return done
}

func (h *Hub) iceServers(c *client) []turn.ICEServer {
	if h.turn == nil {
		return h.ice
	}
	now := time.Now()
	if now.Before(c.iceRefresh) {
		return c.ice
	}
	if !h.turnIssues.allow(now, 2, 64, 1) {
		return h.ice
	}
	relay, refresh := h.turn.Issue(c.sessionID, now)
	c.ice = append(slices.Clone(h.ice), relay)
	c.iceRefresh = refresh
	return c.ice
}

func (h *Hub) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	logger := h.logger.With("remote_addr", r.RemoteAddr)
	h.mu.Lock()
	if h.ShuttingDown() {
		h.mu.Unlock()
		logger.Warn("websocket upgrade rejected", "reason", shutdownReason)
		http.Error(w, "Server shutting down", http.StatusServiceUnavailable)
		return
	}
	h.connections.Add(1)
	h.mu.Unlock()
	defer h.connections.Done()

	conn, err := h.upgrader.Upgrade(w, r, nil)
	if err != nil {
		logger.Warn("websocket upgrade rejected", "reason", err.Error())
		return
	}
	c := &client{conn: conn, out: make(chan message, 64), done: make(chan struct{}), logger: logger}
	cancelClose := context.AfterFunc(h.shutdown, func() {
		c.stop(shutdownReason)
	})
	defer cancelClose()
	writerDone := make(chan struct{})
	go func() {
		defer close(writerDone)
		c.writeLoop()
	}()
	logger.Debug("websocket connected")
	reason := "read_error"
	closeCode := 0
	defer func() {
		c.stop(reason)
		<-writerDone
		h.mu.Lock()
		if h.peers[c.NetworkID] == c {
			delete(h.peers, c.NetworkID)
			h.leave(c, c.stopReason)
		}
		h.mu.Unlock()
		attrs := []any{"network_id", c.NetworkID, "reason", c.stopReason}
		if closeCode != 0 {
			attrs = append(attrs, "websocket_close_code", closeCode)
		}
		logger.Info("websocket disconnected", attrs...)
	}()
	// 控制帧在网络层应答，测量不受游戏主循环轮询间隔影响。
	var lastProbe time.Time
	var probeID string
	conn.SetPongHandler(func(reply string) error {
		if probeID == "" || reply != probeID {
			return nil
		}
		ms := time.Since(lastProbe).Milliseconds()
		probeID = ""
		h.mu.Lock()
		defer h.mu.Unlock()
		if c.lobbyRTT == nil || *c.lobbyRTT != ms {
			c.lobbyRTT = &ms
		}
		if r := c.room; r != nil && r.host == c && r.updateTimer == nil && r.shouldPublishRTT(ms) {
			h.publish(r)
		}
		return nil
	})
	// 给 JSON 转义后的 64 KiB 信令留出空间。
	conn.SetReadLimit(512 * 1024)
	var limits requestLimits
	for {
		conn.SetReadDeadline(time.Now().Add(3 * heartbeat))
		kind, data, err := conn.ReadMessage()
		if err != nil {
			var closed *websocket.CloseError
			var networkErr net.Error
			switch {
			case errors.As(err, &closed):
				closeCode = closed.Code
				reason = "peer_closed"
				if closed.Code == websocket.CloseAbnormalClosure {
					reason = "connection_lost"
				}
			case errors.As(err, &networkErr) && networkErr.Timeout():
				reason = "read_timeout"
			}
			return
		}
		now := time.Now()
		if !limits.frames.allow(now, 64, 96, 1) || !limits.bytes.allow(now, 512*1024, 1024*1024, float64(len(data))) {
			reason = "rate_limited"
			return
		}
		var req request
		if kind != websocket.TextMessage || !utf8.Valid(data) || json.Unmarshal(data, &req) != nil ||
			len(req.ReqID) > 128 || len(req.Payload) == 0 || req.Payload[0] != '{' {
			c.fail("", "INVALID_REQUEST", "Expected a JSON text envelope with an object payload")
			continue
		}
		if !limits.allowRequest(now, req.Type) {
			reason = "rate_limited"
			return
		}
		h.mu.Lock()
		h.handle(c, req)
		h.mu.Unlock()
		if (req.Type == "hello" || req.Type == "ping") && c.NetworkID != 0 && time.Since(lastProbe) >= heartbeat {
			lastProbe = time.Now()
			probeID = strconv.FormatInt(lastProbe.UnixNano(), 10)
			if err := conn.WriteControl(websocket.PingMessage, []byte(probeID), lastProbe.Add(heartbeat)); err != nil {
				reason = "write_error"
				return
			}
		}
	}
}

func decode(c *client, req request, dst any) bool {
	if err := json.Unmarshal(req.Payload, dst); err != nil {
		c.fail(req.ReqID, "INVALID_REQUEST", "Invalid payload fields")
		return false
	}
	return true
}

func (h *Hub) handle(c *client, req request) {
	if c.NetworkID == 0 && req.Type != "hello" {
		c.fail(req.ReqID, "HANDSHAKE_REQUIRED", "Send hello first")
		return
	}
	switch req.Type {
	case "hello":
		var id identity
		if !decode(c, req, &id) {
			return
		}
		if c.NetworkID != 0 || id.NetworkID == 0 || id.Protocol <= 0 || !validName(id.Name) || !validName(id.Version) {
			c.fail(req.ReqID, "INVALID_REQUEST", "Expected initial hello with player, version and nonzero network ID")
			return
		}
		if h.peers[id.NetworkID] != nil {
			c.fail(req.ReqID, "ID_IN_USE", "Network ID already connected")
			return
		}
		c.identity = id
		c.sessionID = rand.Text()
		h.peers[id.NetworkID] = c
		c.logger.Info("lobby session established", "network_id", c.NetworkID)
		c.send("welcome", req.ReqID, fields{
			"sessionId": c.sessionID, "heartbeatIntervalMs": heartbeat.Milliseconds(), "stunServers": h.stun,
			"worldUpdates": true, "worldUpdateAck": true,
		})
	case "ping":
		var p struct {
			ClientTs int64 `json:"clientTs"`
		}
		if decode(c, req, &p) {
			if r := c.room; r != nil && r.host == c {
				expired := false
				now := time.Now()
				for guest, deadline := range r.reserved {
					if !now.Before(deadline) {
						h.removeGuest(r, guest, "reservation_expired")
						expired = true
					}
				}
				if expired {
					h.publish(r)
				}
			}
			c.send("pong", req.ReqID, fields{"clientTs": p.ClientTs, "serverTs": time.Now().UnixMilli(), "lobbyRttMs": c.lobbyRTT})
		}
	case "room.list":
		h.list(c, req)
	case "room.create":
		h.create(c, req)
	case "room.join_request":
		h.join(c, req)
	case "room.bind_guest":
		h.bindGuest(c, req)
	case "room.update":
		h.updateRoom(c, req)
	case "room.close", "room.leave":
		h.exitRoom(c, req)
	case "signal.send":
		h.signal(c, req)
	default:
		c.fail(req.ReqID, "UNKNOWN_TYPE", "Unknown message type")
	}
}

func validName(value string) bool {
	return strings.TrimSpace(value) != "" && len(value) <= 256
}
