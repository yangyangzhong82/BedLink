package lobby

import (
	"crypto/rand"
	"encoding/json"
	"slices"
	"strings"
	"time"
)

type summary struct {
	ID           string   `json:"roomId"`
	Name         string   `json:"roomName"`
	World        string   `json:"worldName"`
	HostName     string   `json:"hostName"`
	PlayerNames  []string `json:"playerNames,omitempty"`
	Mode         string   `json:"gameMode"`
	Version      string   `json:"mcVersion"`
	Protocol     int      `json:"protocolVersion"`
	HostLobbyRTT *int64   `json:"hostLobbyRttMs,omitempty"`
	Players      int      `json:"currentPlayers"`
	Capacity     int      `json:"maxPlayers"`
	Locked       bool     `json:"hasPassword"`
	Region       string   `json:"region"`
	Tags         []string `json:"tags"`
	State        string   `json:"state"`
}

type room struct {
	info summary
	host *client
	// 成员随大厅连接保留，信令授权有独立的过期时间。
	guests map[*client]time.Time
	// 有世界人数上报时，仅未进世界的申请需要额外预留名额。
	reported       bool
	relayOnly      bool
	reserved       map[*client]time.Time
	updateTimer    *time.Timer
	lastRTTPublish time.Time
}

func validPlayerNames(names []string) bool {
	if len(names) > 1024 {
		return false
	}
	bytes := 0
	for _, name := range names {
		bytes += len(name)
		if bytes > 32*1024 || !validName(name) {
			return false
		}
	}
	return true
}

func (h *Hub) broadcast(payload fields) {
	for _, peer := range h.peers {
		peer.send("room.delta", "", payload)
	}
}

func (r *room) refreshOccupancy() {
	if !r.reported {
		r.info.Players = 1 + len(r.guests)
	}
	r.info.State = "open"
	if r.info.Players >= r.info.Capacity-len(r.reserved) {
		r.info.State = "full"
	}
}

// 只有延迟变化时才限频，其他房间更新直接带上最新测量值。
func (r *room) shouldPublishRTT(ms int64) bool {
	if r.info.HostLobbyRTT == nil {
		return true
	}
	diff := ms - *r.info.HostLobbyRTT
	return (diff >= 10 || diff <= -10) && time.Since(r.lastRTTPublish) >= 15*time.Second
}

func (h *Hub) publish(r *room) {
	r.info.HostLobbyRTT = r.host.lobbyRTT
	r.lastRTTPublish = time.Now()
	r.refreshOccupancy()
	h.broadcast(fields{"op": "upsert", "roomId": r.info.ID, "room": r.info})
}

func (h *Hub) list(c *client, req request) {
	var p struct {
		Chunked bool `json:"chunked"`
		Filter  struct {
			Protocol int    `json:"protocolVersion"`
			Keyword  string `json:"keyword"`
			Region   string `json:"region"`
		} `json:"filter"`
	}
	if !decode(c, req, &p) {
		return
	}
	rooms := []summary{}
	keyword := strings.ToLower(strings.TrimSpace(p.Filter.Keyword))
	for _, r := range h.rooms {
		info := r.info
		if p.Filter.Protocol != 0 && p.Filter.Protocol != info.Protocol || p.Filter.Region != "" && p.Filter.Region != info.Region {
			continue
		}
		if strings.Contains(strings.ToLower(info.Name+" "+info.World+" "+info.HostName), keyword) {
			rooms = append(rooms, info)
		}
	}
	c.send("room.snapshot", req.ReqID, roomSnapshot{rooms, p.Chunked})
}

type roomSnapshot struct {
	rooms   []summary
	chunked bool
}

// 整份快照占一个队列位置，由写协程连续发送。快照后的实时更新不会插到分页之间。
func (c *client) writeSnapshot(msg message, snapshot roomSnapshot) error {
	const pageRooms = 64
	pageBytes := 256 * 1024
	if !snapshot.chunked {
		pageBytes = 960 * 1024 // 给旧客户端的 1 MiB 帧预留信封空间。
	}
	page := make([]json.RawMessage, 0, pageRooms)
	size := 0
	first := true
	flush := func() error {
		msg.Payload = fields{"rooms": page, "append": !first}
		if err := c.writeMessage(msg); err != nil {
			return err
		}
		first = false
		page = page[:0]
		size = 0
		return nil
	}
	for _, room := range snapshot.rooms {
		raw, err := json.Marshal(room)
		if err != nil {
			return err
		}
		if len(page) > 0 && (size+len(raw)+1 > pageBytes || snapshot.chunked && len(page) == pageRooms) {
			if err := flush(); err != nil {
				return err
			}
		}
		if !first && !snapshot.chunked {
			// 旧客户端认识增量消息，但会用每个 room.snapshot 替换整个列表。
			delta := message{"room.delta", "", msg.Time, fields{"op": "upsert", "roomId": room.ID, "room": raw}}
			if err := c.writeMessage(delta); err != nil {
				return err
			}
			continue
		}
		page = append(page, raw)
		size += len(raw) + 1
	}
	if first || len(page) > 0 {
		return flush()
	}
	return nil
}

func (h *Hub) create(c *client, req request) {
	var p struct {
		HostName    string   `json:"hostName"`
		PlayerNames []string `json:"playerNames"`
		Name        string   `json:"roomName"`
		World       string   `json:"worldName"`
		Mode        string   `json:"gameMode"`
		Capacity    int      `json:"maxPlayers"`
		Players     *int     `json:"currentPlayers"`
		Password    string   `json:"password"`
		Region      string   `json:"region"`
		Tags        []string `json:"tags"`
		HostID      uint64   `json:"hostNetherNetId"`
		RelayOnly   bool     `json:"relayOnly"`
	}
	if !decode(c, req, &p) {
		return
	}
	if c.room != nil {
		code := "ALREADY_IN_ROOM"
		if c.room.host == c {
			code = "HOST_ALREADY_ACTIVE"
		}
		c.fail(req.ReqID, code, "Leave the active room first")
		return
	}
	if p.RelayOnly && h.turn == nil {
		c.fail(req.ReqID, "TURN_REQUIRED", "Relay-only rooms require TURN")
		return
	}
	if p.Password != "" {
		c.fail(req.ReqID, "PASSWORD_UNSUPPORTED", "Only public rooms are supported")
		return
	}
	if p.HostName == "" {
		p.HostName = c.Name
	}
	if p.HostID != c.NetworkID || !validName(p.Name) || !validName(p.World) || !validName(p.HostName) ||
		!validPlayerNames(p.PlayerNames) || p.Capacity < 1 ||
		p.Players != nil && *p.Players < 0 || len(p.Mode) > 64 || len(p.Region) > 64 || len(p.Tags) > 16 {
		c.fail(req.ReqID, "INVALID_REQUEST", "Invalid room details or host network ID")
		return
	}
	for _, tag := range p.Tags {
		if !validName(tag) {
			c.fail(req.ReqID, "INVALID_REQUEST", "Invalid room tag")
			return
		}
	}
	if p.Tags == nil {
		p.Tags = []string{}
	}
	r := &room{
		info: summary{
			ID: rand.Text(), Name: p.Name, World: p.World, HostName: p.HostName, Mode: p.Mode, PlayerNames: p.PlayerNames,
			Version: c.Version, Protocol: c.Protocol, Capacity: p.Capacity, Region: p.Region, Tags: p.Tags,
			HostLobbyRTT: c.lobbyRTT,
		},
		host: c, relayOnly: p.RelayOnly, guests: make(map[*client]time.Time), lastRTTPublish: time.Now(),
	}
	if p.Players != nil {
		r.reported = true
		r.reserved = make(map[*client]time.Time)
		r.info.Players = *p.Players
	}
	h.rooms[r.info.ID] = r
	c.room = r
	c.logger.Info("room created", "network_id", c.NetworkID, "room_id", r.info.ID)
	r.refreshOccupancy()
	c.send("room.created", req.ReqID, fields{"roomId": r.info.ID, "room": r.info})
	h.broadcast(fields{"op": "upsert", "roomId": r.info.ID, "room": r.info})
}

func (h *Hub) updateRoom(c *client, req request) {
	var p struct {
		PlayerNames []string `json:"playerNames"`
		RoomID      string   `json:"roomId"`
		World       string   `json:"worldName"`
		Mode        string   `json:"gameMode"`
		Players     *int     `json:"currentPlayers"`
		Capacity    int      `json:"maxPlayers"`
		Peers       []uint64 `json:"connectedPeers"`
	}
	if !decode(c, req, &p) {
		return
	}
	r := c.room
	if r == nil || r.host != c || r.info.ID != p.RoomID || !r.reported || !validName(p.World) ||
		len(p.Mode) > 64 || p.Players == nil || *p.Players < 0 || p.Capacity < 1 || !validPlayerNames(p.PlayerNames) {
		c.fail(req.ReqID, "INVALID_REQUEST", "Expected the host's current world details")
		return
	}
	changed := r.info.World != p.World || r.info.Mode != p.Mode || r.info.Players != *p.Players ||
		r.info.Capacity != p.Capacity || !slices.Equal(r.info.PlayerNames, p.PlayerNames)
	r.info.World, r.info.Mode = p.World, p.Mode
	r.info.Players, r.info.Capacity = *p.Players, p.Capacity
	r.info.PlayerNames = p.PlayerNames
	connected := make(map[uint64]struct{}, len(p.Peers))
	for _, id := range p.Peers {
		connected[id] = struct{}{}
	}
	for guest := range r.guests {
		_, reserved := r.reserved[guest]
		if _, ok := connected[guest.NetworkID]; ok {
			changed = changed || reserved
			delete(r.reserved, guest)
		} else if !reserved {
			h.removeGuest(r, guest, "world_update")
		}
	}
	if req.ReqID != "" {
		c.send("room.updated", req.ReqID, fields{"roomId": r.info.ID})
	}
	if changed {
		// 容量立即生效，展示更新合并到同一个短窗口。
		r.refreshOccupancy()
		if r.updateTimer == nil {
			r.updateTimer = time.AfterFunc(500*time.Millisecond, func() {
				h.mu.Lock()
				defer h.mu.Unlock()
				r.updateTimer = nil
				if r.host.room == r {
					h.publish(r)
				}
			})
		}
	}
}

func (h *Hub) removeGuest(r *room, guest *client, reason string) {
	guest.room = nil
	delete(r.guests, guest)
	delete(r.reserved, guest)
	guest.logger.Info("room left", "network_id", guest.NetworkID, "room_id", r.info.ID, "reason", reason)
	guest.send("room.left", "", fields{"roomId": r.info.ID, "reason": reason})
	r.host.send("room.peer_left", "", fields{"roomId": r.info.ID, "guestNetherNetId": guest.NetworkID})
}

func (h *Hub) join(c *client, req request) {
	var p struct {
		RoomID    string `json:"roomId"`
		GuestID   uint64 `json:"guestNetherNetId"`
		Protocol  int    `json:"protocolVersion"`
		RelayOnly bool   `json:"relayOnly"`
	}
	if !decode(c, req, &p) {
		return
	}
	r := h.rooms[p.RoomID]
	switch {
	case r == nil:
		c.fail(req.ReqID, "ROOM_NOT_FOUND", "Room has closed")
	case c == r.host || c.room != nil && c.room != r:
		c.fail(req.ReqID, "ALREADY_IN_ROOM", "Leave the active room first")
	case p.GuestID != c.NetworkID:
		c.fail(req.ReqID, "INVALID_REQUEST", "Guest ID must match hello")
	case p.Protocol != c.Protocol || c.Protocol != r.info.Protocol:
		c.fail(req.ReqID, "PROTOCOL_MISMATCH", "Game protocol versions differ")
	case c.room == nil && r.info.State == "full":
		c.fail(req.ReqID, "ROOM_FULL", "Room is full")
	default:
		now := time.Now()
		deadline := now.Add(grantTTL)
		// 重复申请不能延长仍在等待进世界的名额或授权。
		if reserved, ok := r.reserved[c]; ok {
			if !now.Before(reserved) {
				h.removeGuest(r, c, "reservation_expired")
				h.publish(r)
				c.fail(req.ReqID, "SIGNAL_UNAUTHORIZED", "Room signaling grant expired")
				return
			}
			deadline = r.guests[c]
		}
		hostICE, guestICE := h.iceServers(r.host), h.iceServers(c)
		// 仅中继会过滤两端的直连候选。签发配额耗尽时不占用名额。
		if (p.RelayOnly || r.relayOnly) && (len(hostICE) <= len(h.ice) || len(guestICE) <= len(h.ice)) {
			c.fail(req.ReqID, "TURN_REQUIRED", "TURN is unavailable for this connection")
			return
		}
		ttl := int((deadline.Sub(now) + time.Second - 1) / time.Second)
		if !r.host.send("room.peer_authorized", "", fields{
			"roomId": r.info.ID, "guestNetherNetId": c.NetworkID, "guestName": c.Name, "iceServers": hostICE, "ttlSec": ttl,
		}) {
			c.fail(req.ReqID, "ROOM_NOT_FOUND", "Host disconnected")
			return
		}
		newMember := c.room == nil
		c.room = r
		r.guests[c] = deadline
		if r.reported && newMember {
			r.reserved[c] = now.Add(reservationTTL)
		}
		c.send("room.join_approved", req.ReqID, fields{
			"roomId": r.info.ID, "hostNetherNetId": r.host.NetworkID, "roomName": r.info.Name,
			"worldName": r.info.World, "iceServers": guestICE, "ttlSec": ttl,
		})
		if newMember {
			c.logger.Info("room joined", "network_id", c.NetworkID, "room_id", r.info.ID, "host_network_id", r.host.NetworkID)
			h.publish(r)
		}
	}
}

// A guest can enter the lobby before Minecraft assigns its transport ID.
// Move its existing grant on the same socket, keeping the reserved seat.
func (h *Hub) bindGuest(c *client, req request) {
	var p struct {
		RoomID string `json:"roomId"`
		ID     uint64 `json:"guestNetherNetId"`
	}
	if !decode(c, req, &p) {
		return
	}
	r := c.room
	if r == nil || r.info.ID != p.RoomID || r.host == c || p.ID == 0 {
		c.fail(req.ReqID, "INVALID_REQUEST", "Expected an active guest and a nonzero transport ID")
		return
	}
	remaining := time.Until(r.guests[c])
	if remaining <= 0 {
		c.fail(req.ReqID, "SIGNAL_UNAUTHORIZED", "Room signaling grant expired")
		return
	}
	if other := h.peers[p.ID]; other != nil && other != c {
		c.fail(req.ReqID, "ID_IN_USE", "Network ID already connected")
		return
	}
	if p.ID != c.NetworkID {
		if !r.host.send("room.peer_left", "", fields{"roomId": p.RoomID, "guestNetherNetId": c.NetworkID}) ||
			!r.host.send("room.peer_authorized", "", fields{
				"roomId": p.RoomID, "guestNetherNetId": p.ID, "guestName": c.Name, "iceServers": h.iceServers(r.host),
				"ttlSec": int((remaining + time.Second - 1) / time.Second),
			}) {
			c.fail(req.ReqID, "ROOM_NOT_FOUND", "Host disconnected")
			return
		}
		delete(h.peers, c.NetworkID)
		c.NetworkID = p.ID
		h.peers[p.ID] = c
	}
	c.send("room.guest_bound", req.ReqID, fields{"roomId": p.RoomID, "guestNetherNetId": p.ID})
}

func (h *Hub) exitRoom(c *client, req request) {
	var p struct {
		RoomID string `json:"roomId"`
	}
	if !decode(c, req, &p) {
		return
	}
	r := c.room
	if r == nil || r.info.ID != p.RoomID {
		c.fail(req.ReqID, "ROOM_NOT_FOUND", "No matching active room")
		return
	}
	if (req.Type == "room.close") != (r.host == c) {
		c.fail(req.ReqID, "INVALID_REQUEST", "Host must close the room and guests must leave")
		return
	}
	reply := "room.left"
	if r.host == c {
		reply = "room.closed"
	}
	c.send(reply, req.ReqID, fields{"roomId": p.RoomID})
	h.leave(c, "requested")
}

func (h *Hub) leave(c *client, reason string) {
	r := c.room
	if r == nil {
		return
	}
	c.room = nil
	if c == r.host {
		if r.updateTimer != nil {
			r.updateTimer.Stop()
		}
		delete(h.rooms, r.info.ID)
		c.logger.Info("room closed", "network_id", c.NetworkID, "room_id", r.info.ID, "reason", reason)
		for guest := range r.guests {
			guest.room = nil
		}
		removal := fields{"op": "remove", "roomId": r.info.ID}
		if reason != "requested" && reason != shutdownReason {
			removal["reason"] = "host_offline"
		}
		h.broadcast(removal)
		return
	}
	delete(r.guests, c)
	delete(r.reserved, c)
	c.logger.Info("room left", "network_id", c.NetworkID, "room_id", r.info.ID, "reason", reason)
	r.host.send("room.peer_left", "", fields{"roomId": r.info.ID, "guestNetherNetId": c.NetworkID})
	h.publish(r)
}
