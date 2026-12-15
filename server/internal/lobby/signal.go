package lobby

import (
	"strings"
	"time"
)

type signal struct {
	RoomID    string `json:"roomId"`
	From      uint64 `json:"from"`
	To        uint64 `json:"to"`
	MessageID string `json:"messageId"`
	Data      string `json:"data"`
}

func (h *Hub) signal(c *client, req request) {
	var p signal
	if !decode(c, req, &p) {
		return
	}
	if !validName(p.MessageID) || len(p.Data) == 0 || len(p.Data) > maxSignal {
		c.fail(req.ReqID, "INVALID_REQUEST", "Expected a message ID and 1 to 65536 bytes of signal data")
		return
	}
	r := c.room
	to := h.peers[p.To]
	if r == nil || r.info.ID != p.RoomID || p.From != c.NetworkID || to == nil || to == c || to.room != r {
		c.fail(req.ReqID, "SIGNAL_UNAUTHORIZED", "No matching room route")
		return
	}
	guest := c
	if c == r.host {
		guest = to
	} else if to != r.host {
		c.fail(req.ReqID, "SIGNAL_UNAUTHORIZED", "Guests may only signal their host")
		return
	}
	now := time.Now()
	reserved, waiting := r.reserved[guest]
	if waiting && !now.Before(reserved) {
		h.removeGuest(r, guest, "reservation_expired")
		h.publish(r)
		return
	}
	if !now.Before(r.guests[guest]) {
		c.fail(req.ReqID, "SIGNAL_UNAUTHORIZED", "Room signaling grant expired")
		return
	}
	if !to.send("signal.deliver", "", p) {
		c.fail(req.ReqID, "PEER_OFFLINE", "Peer disconnected")
		return
	}
	// 房主已回复握手，给资源包下载和世界加载留出剩余授权时间。
	// 客机单方发包和普通心跳不续期。
	if waiting && c == r.host && strings.HasPrefix(p.Data, "CONNECTRESPONSE ") {
		r.reserved[guest] = r.guests[guest]
	}
	if req.ReqID != "" {
		c.send("signal.sent", req.ReqID, fields{"roomId": p.RoomID, "messageId": p.MessageID})
	}
}
