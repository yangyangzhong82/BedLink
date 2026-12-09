package lobby

import (
	"crypto/rand"
	"strings"
	"time"
)

type summary struct {
	ID       string   `json:"roomId"`
	Name     string   `json:"roomName"`
	World    string   `json:"worldName"`
	HostName string   `json:"hostName"`
	Mode     string   `json:"gameMode"`
	Version  string   `json:"mcVersion"`
	Protocol int      `json:"protocolVersion"`
	Players  int      `json:"currentPlayers"`
	Capacity int      `json:"maxPlayers"`
	Locked   bool     `json:"hasPassword"`
	Region   string   `json:"region"`
	Tags     []string `json:"tags"`
	State    string   `json:"state"`
}

type room struct {
	info summary
	host *client
	// 成员随大厅连接保留，信令授权有独立的过期时间。
	guests map[*client]time.Time
}

func (h *Hub) broadcast(payload fields) {
	for _, peer := range h.peers {
		peer.send("room.delta", "", payload)
	}
}

func (r *room) refreshOccupancy() {
	r.info.Players = 1 + len(r.guests)
	r.info.State = "open"
	if r.info.Players >= r.info.Capacity {
		r.info.State = "full"
	}
}

func (h *Hub) publish(r *room) {
	r.refreshOccupancy()
	h.broadcast(fields{"op": "upsert", "roomId": r.info.ID, "room": r.info})
}

func (h *Hub) list(c *client, req request) {
	var p struct {
		Filter struct {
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
	c.send("room.snapshot", req.ReqID, fields{"rooms": rooms})
}

func (h *Hub) create(c *client, req request) {
	var p struct {
		Name     string   `json:"roomName"`
		World    string   `json:"worldName"`
		Mode     string   `json:"gameMode"`
		Capacity int      `json:"maxPlayers"`
		Password string   `json:"password"`
		Region   string   `json:"region"`
		Tags     []string `json:"tags"`
		HostID   uint64   `json:"hostNetherNetId"`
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
	if p.Password != "" {
		c.fail(req.ReqID, "PASSWORD_UNSUPPORTED", "Only public rooms are supported")
		return
	}
	if p.HostID != c.NetworkID || !validName(p.Name) || !validName(p.World) || p.Capacity < 1 ||
		len(p.Mode) > 64 || len(p.Region) > 64 || len(p.Tags) > 16 {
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
			ID: rand.Text(), Name: p.Name, World: p.World, HostName: c.Name, Mode: p.Mode,
			Version: c.Version, Protocol: c.Protocol, Capacity: p.Capacity, Region: p.Region, Tags: p.Tags,
		},
		host: c, guests: make(map[*client]time.Time),
	}
	h.rooms[r.info.ID] = r
	c.room = r
	r.refreshOccupancy()
	c.send("room.created", req.ReqID, fields{"roomId": r.info.ID, "room": r.info})
	h.broadcast(fields{"op": "upsert", "roomId": r.info.ID, "room": r.info})
}

func (h *Hub) join(c *client, req request) {
	var p struct {
		RoomID   string `json:"roomId"`
		GuestID  uint64 `json:"guestNetherNetId"`
		Protocol int    `json:"protocolVersion"`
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
	case c.room == nil && r.info.Players >= r.info.Capacity:
		c.fail(req.ReqID, "ROOM_FULL", "Room is full")
	default:
		ttl := int(grantTTL.Seconds())
		if !r.host.send("room.peer_authorized", "", fields{
			"roomId": r.info.ID, "guestNetherNetId": c.NetworkID, "guestName": c.Name, "iceServers": h.ice, "ttlSec": ttl,
		}) {
			c.fail(req.ReqID, "ROOM_NOT_FOUND", "Host disconnected")
			return
		}
		newMember := c.room == nil
		c.room = r
		r.guests[c] = time.Now().Add(grantTTL)
		c.send("room.join_approved", req.ReqID, fields{
			"roomId": r.info.ID, "hostNetherNetId": r.host.NetworkID, "roomName": r.info.Name,
			"worldName": r.info.World, "iceServers": h.ice, "ttlSec": ttl,
		})
		if newMember {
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
		r.host.send("room.peer_left", "", fields{"roomId": p.RoomID, "guestNetherNetId": c.NetworkID})
		delete(h.peers, c.NetworkID)
		c.NetworkID = p.ID
		h.peers[p.ID] = c
		r.host.send("room.peer_authorized", "", fields{
			"roomId": p.RoomID, "guestNetherNetId": p.ID, "guestName": c.Name, "iceServers": h.ice,
			"ttlSec": int((remaining + time.Second - 1) / time.Second),
		})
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
	h.leave(c)
}

func (h *Hub) leave(c *client) {
	r := c.room
	if r == nil {
		return
	}
	c.room = nil
	if c == r.host {
		delete(h.rooms, r.info.ID)
		for guest := range r.guests {
			guest.room = nil
		}
		h.broadcast(fields{"op": "remove", "roomId": r.info.ID})
		return
	}
	delete(r.guests, c)
	r.host.send("room.peer_left", "", fields{"roomId": r.info.ID, "guestNetherNetId": c.NetworkID})
	h.publish(r)
}
