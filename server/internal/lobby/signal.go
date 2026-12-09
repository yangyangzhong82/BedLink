package lobby

import "time"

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
	if !time.Now().Before(r.guests[guest]) {
		c.fail(req.ReqID, "SIGNAL_UNAUTHORIZED", "Room signaling grant expired")
		return
	}
	if !to.send("signal.deliver", "", p) {
		c.fail(req.ReqID, "PEER_OFFLINE", "Peer disconnected")
		return
	}
	if req.ReqID != "" {
		c.send("signal.sent", req.ReqID, fields{"roomId": p.RoomID, "messageId": p.MessageID})
	}
}
