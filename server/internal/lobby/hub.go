package lobby

import (
	"crypto/rand"
	"encoding/json"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"bedlink/server/internal/turn"

	"github.com/gorilla/websocket"
)

const (
	heartbeat = 5 * time.Second
	grantTTL  = 10 * time.Minute
	maxSignal = 64 * 1024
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
	sessionID string
	conn      *websocket.Conn
	out       chan message
	done      chan struct{}
	once      sync.Once
	room      *room
	lobbyRTT  *int64
}

func (c *client) stop() {
	c.once.Do(func() {
		close(c.done)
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
		c.stop()
		return false
	}
}

func (c *client) fail(reqID, code, details string) {
	c.send("error", reqID, fields{"code": code, "message": details})
}

func (c *client) writeLoop() {
	defer c.stop()
	for {
		select {
		case <-c.done:
			return
		case msg := <-c.out:
			c.conn.SetWriteDeadline(time.Now().Add(heartbeat))
			if err := c.conn.WriteJSON(msg); err != nil {
				return
			}
		}
	}
}

type Hub struct {
	mu       sync.Mutex
	peers    map[uint64]*client
	rooms    map[string]*room
	stun     []string
	ice      []turn.ICEServer
	turn     *turn.CredentialIssuer
	upgrader websocket.Upgrader
}

func New(stun []string) *Hub {
	return NewWithTURN(stun, nil)
}

func NewWithTURN(stun []string, issuer *turn.CredentialIssuer) *Hub {
	ice := []turn.ICEServer{}
	for _, url := range stun {
		ice = append(ice, turn.ICEServer{URLs: []string{url}})
	}
	return &Hub{peers: make(map[uint64]*client), rooms: make(map[string]*room), stun: stun, ice: ice, turn: issuer}
}

func (h *Hub) iceServers(c *client) []turn.ICEServer {
	if h.turn == nil {
		return h.ice
	}
	servers := append([]turn.ICEServer{}, h.ice...)
	return append(servers, h.turn.Issue(c.sessionID))
}

func (h *Hub) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	conn, err := h.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	c := &client{conn: conn, out: make(chan message, 64), done: make(chan struct{})}
	defer func() {
		c.stop()
		h.mu.Lock()
		defer h.mu.Unlock()
		if h.peers[c.NetworkID] == c {
			delete(h.peers, c.NetworkID)
			h.leave(c)
		}
	}()
	go c.writeLoop()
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
			if r := c.room; r != nil && r.host == c {
				r.info.HostLobbyRTT = c.lobbyRTT
				h.publish(r)
			}
		}
		return nil
	})
	// 给 JSON 转义后的 64 KiB 信令留出空间。
	conn.SetReadLimit(512 * 1024)
	for {
		conn.SetReadDeadline(time.Now().Add(3 * heartbeat))
		kind, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		var req request
		if kind != websocket.TextMessage || !utf8.Valid(data) || json.Unmarshal(data, &req) != nil ||
			len(req.ReqID) > 128 || len(req.Payload) == 0 || req.Payload[0] != '{' {
			c.fail("", "INVALID_REQUEST", "Expected a JSON text envelope with an object payload")
			continue
		}
		h.mu.Lock()
		h.handle(c, req)
		h.mu.Unlock()
		if (req.Type == "hello" || req.Type == "ping") && c.NetworkID != 0 && time.Since(lastProbe) >= heartbeat {
			lastProbe = time.Now()
			probeID = strconv.FormatInt(lastProbe.UnixNano(), 10)
			if err := conn.WriteControl(websocket.PingMessage, []byte(probeID), lastProbe.Add(heartbeat)); err != nil {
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
		c.send("welcome", req.ReqID, fields{"sessionId": c.sessionID, "heartbeatIntervalMs": heartbeat.Milliseconds(), "stunServers": h.stun, "worldUpdates": true})
	case "ping":
		var p struct {
			ClientTs int64 `json:"clientTs"`
		}
		if decode(c, req, &p) {
			if r := c.room; r != nil && r.host == c {
				expired := false
				for guest := range r.reserved {
					if !time.Now().Before(r.guests[guest]) {
						h.removeGuest(r, guest)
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
