package main

import (
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

type room struct {
	RoomID, RoomName, WorldName, HostName, MCVersion string
	ProtocolVersion, CurrentPlayers, MaxPlayers      int
}

type payload struct {
	Rooms                             []room
	RoomID, Op, Code, Message         string
	HostNetherNetID, GuestNetherNetID uint64
	ICEServers                        []struct {
		URLs                 []string
		Username, Credential string
	}
	From, To uint64
	Data     string
}

type fields = map[string]any

type lobby struct {
	ws      *websocket.Conn
	writeMu sync.Mutex
	id      uint64
	roomID  string
}

func networkID() uint64 {
	var b [8]byte
	rand.Read(b[:])
	return binary.LittleEndian.Uint64(b[:]) | 1
}

func connect(url, version string, protocol int) (*lobby, error) {
	dialer := websocket.Dialer{HandshakeTimeout: 8 * time.Second}
	ws, _, err := dialer.Dial(url, nil)
	if err != nil {
		return nil, err
	}
	ws.SetReadLimit(1 << 20)
	ws.SetReadDeadline(time.Now().Add(12 * time.Second))
	c := &lobby{ws: ws, id: networkID()}
	_, err = c.request("hello", fields{
		"clientNetherNetId": c.id, "playerName": "BedLinkCheck", "mcVersion": version, "protocolVersion": protocol,
	}, "welcome")
	if err != nil {
		ws.Close()
		return nil, err
	}
	return c, nil
}

func (c *lobby) send(kind string, body fields) error {
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	c.ws.SetWriteDeadline(time.Now().Add(3 * time.Second))
	return c.ws.WriteJSON(fields{"type": kind, "payload": body})
}

func (c *lobby) read() (string, payload, error) {
	var msg struct {
		Type    string
		Payload payload
	}
	if err := c.ws.ReadJSON(&msg); err != nil {
		return "", payload{}, err
	}
	p := msg.Payload
	if msg.Type == "error" {
		return "", p, fmt.Errorf("%s (%s)", p.Code, p.Message)
	}
	if c.roomID != "" && p.RoomID == c.roomID {
		if msg.Type == "room.delta" && p.Op == "remove" {
			return "", p, errors.New("房主已关闭房间或离线")
		}
		if msg.Type == "room.left" {
			return "", p, errors.New("大厅已移除测试客机")
		}
	}
	return msg.Type, p, nil
}

func (c *lobby) request(kind string, body fields, want string) (payload, error) {
	if err := c.send(kind, body); err != nil {
		return payload{}, err
	}
	for {
		t, p, err := c.read()
		if err != nil || t == want {
			return p, err
		}
	}
}

func listRooms(url string) ([]room, error) {
	// 浏览连接不占房间名额。选定房间后按其实际版本重新握手。
	c, err := connect(url, "BedLinkCheck", 1)
	if err != nil {
		return nil, err
	}
	defer c.ws.Close()
	if err := c.send("room.list", fields{"chunked": true}); err != nil {
		return nil, err
	}
	// 大厅按顺序处理请求，pong 标记本次快照的所有分页均已发完。
	if err := c.send("ping", fields{}); err != nil {
		return nil, err
	}
	var rooms []room
	for {
		t, p, err := c.read()
		if err != nil {
			return nil, err
		}
		switch t {
		case "room.snapshot":
			rooms = append(rooms, p.Rooms...)
		case "pong":
			return rooms, nil
		}
	}
}

func (c *lobby) join(r room) (payload, error) {
	c.roomID = r.RoomID
	approval, err := c.request("room.join_request", fields{
		"roomId": r.RoomID, "guestNetherNetId": c.id, "protocolVersion": r.ProtocolVersion,
	}, "room.join_approved")
	if err != nil {
		return payload{}, fmt.Errorf("申请入房失败，%w", err)
	}
	if approval.RoomID != r.RoomID || approval.HostNetherNetID == 0 {
		return payload{}, errors.New("大厅返回的入房授权无效")
	}
	// 和游戏从主菜单进房一样，将浏览 ID 换成实际传输 ID。
	guest := networkID()
	bound, err := c.request("room.bind_guest", fields{"roomId": r.RoomID, "guestNetherNetId": guest}, "room.guest_bound")
	if err != nil {
		return payload{}, fmt.Errorf("绑定客机 ID 失败，%w", err)
	}
	if bound.RoomID != r.RoomID || bound.GuestNetherNetID != guest {
		return payload{}, errors.New("客机 ID 绑定结果不匹配")
	}
	c.id = guest
	return approval, nil
}
