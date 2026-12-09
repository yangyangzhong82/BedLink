package lobby_test

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"bedlink/server/internal/lobby"
	"github.com/gorilla/websocket"
)

type peer struct {
	*websocket.Conn
	id int
}

type payload = map[string]any

func connectPeer(t *testing.T, url string, id int, name string) peer {
	t.Helper()
	conn, _, err := websocket.DefaultDialer.Dial(url, nil)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { conn.Close() })
	p := peer{conn, id}
	p.send(t, "hello", payload{
		"clientNetherNetId": id, "playerName": name, "mcVersion": "1.26.60", "protocolVersion": 1,
	})
	if session, _ := p.receive(t, "welcome")["sessionId"].(string); session == "" {
		t.Fatalf("%s 握手成功消息缺少 sessionId", name)
	}
	return p
}

func (p peer) send(t *testing.T, kind string, body payload) {
	t.Helper()
	p.SetWriteDeadline(time.Now().Add(3 * time.Second))
	if err := p.WriteJSON(payload{"type": kind, "reqId": kind, "payload": body}); err != nil {
		t.Fatalf("客户端 %d 发送 %s 失败：%v", p.id, kind, err)
	}
}

func (p peer) receive(t *testing.T, want string) payload {
	t.Helper()
	p.SetReadDeadline(time.Now().Add(3 * time.Second))
	for {
		var msg struct {
			Type    string  `json:"type"`
			Payload payload `json:"payload"`
		}
		if err := p.ReadJSON(&msg); err != nil {
			t.Fatalf("客户端 %d 等待 %s 失败：%v", p.id, want, err)
		}
		if msg.Type == want {
			return msg.Payload
		}
		if msg.Type != "room.delta" {
			t.Fatalf("客户端 %d 期待 %s，收到 %s：%v", p.id, want, msg.Type, msg.Payload)
		}
	}
}

func (p peer) rooms(t *testing.T) []any {
	t.Helper()
	p.send(t, "room.list", payload{})
	rooms, ok := p.receive(t, "room.snapshot")["rooms"].([]any)
	if !ok {
		t.Fatal("房间列表缺少 rooms 数组")
	}
	return rooms
}

func checkSignal(t *testing.T, from, to peer, roomID, signal string) {
	t.Helper()
	body := payload{"roomId": roomID, "from": from.id, "to": to.id, "messageId": signal, "data": "BedLink " + signal}
	from.send(t, "signal.send", body)
	ack := from.receive(t, "signal.sent")
	got := to.receive(t, "signal.deliver")
	if ack["messageId"] != signal || got["messageId"] != signal || got["data"] != body["data"] ||
		got["roomId"] != roomID || got["from"] != float64(from.id) || got["to"] != float64(to.id) {
		t.Fatalf("%s 信令有误，确认 %v，投递 %v", signal, ack, got)
	}
}

func TestLobbySession(t *testing.T) {
	mux := http.NewServeMux()
	mux.Handle("GET /ws", lobby.New([]string{}))
	server := httptest.NewServer(mux)
	t.Cleanup(server.Close)
	url := "ws" + strings.TrimPrefix(server.URL, "http") + "/ws"

	t.Log("房主和客机连接大厅", url)
	host := connectPeer(t, url, 11, "Host")
	guest := connectPeer(t, url, 22, "Guest")

	t.Log("房主建房，客机查询列表")
	host.send(t, "room.create", payload{
		"hostNetherNetId": host.id, "roomName": "Lobby", "worldName": "World", "maxPlayers": 2,
	})
	roomID, _ := host.receive(t, "room.created")["roomId"].(string)
	rooms := guest.rooms(t)
	if roomID == "" || len(rooms) != 1 {
		t.Fatalf("建房后列表有误：%v", rooms)
	}
	room, _ := rooms[0].(map[string]any)
	if room["roomId"] != roomID || room["roomName"] != "Lobby" {
		t.Fatalf("列表中的房间与新建房间不符：%v", room)
	}

	t.Log("客机申请入房，双方收到授权")
	guest.send(t, "room.join_request", payload{"roomId": roomID, "guestNetherNetId": guest.id, "protocolVersion": 1})
	approved := guest.receive(t, "room.join_approved")
	authorized := host.receive(t, "room.peer_authorized")
	if approved["roomId"] != roomID || approved["hostNetherNetId"] != float64(host.id) ||
		authorized["roomId"] != roomID || authorized["guestNetherNetId"] != float64(guest.id) {
		t.Fatalf("入房授权信息有误：%v，%v", approved, authorized)
	}

	t.Log("转发客机的 offer 和房主的 answer")
	checkSignal(t, guest, host, roomID, "offer")
	checkSignal(t, host, guest, roomID, "answer")

	t.Log("客机断线，房主收到通知，房间恢复空位")
	guest.Close()
	left := host.receive(t, "room.peer_left")
	if left["roomId"] != roomID || left["guestNetherNetId"] != float64(guest.id) {
		t.Fatalf("退房通知有误：%v", left)
	}
	rooms = host.rooms(t)
	if len(rooms) != 1 {
		t.Fatalf("客机断线后房主的房间丢失：%v", rooms)
	}
	room, _ = rooms[0].(map[string]any)
	if room["roomId"] != roomID || room["currentPlayers"] != 1.0 || room["state"] != "open" {
		t.Fatalf("客机断线后未释放空位：%v", room)
	}

	t.Log("客机重连，房主断线，房间从大厅移除")
	guest = connectPeer(t, url, guest.id, "Guest")
	host.Close()
	removed := guest.receive(t, "room.delta")
	if removed["op"] != "remove" || removed["roomId"] != roomID || len(guest.rooms(t)) != 0 {
		t.Fatalf("房主断线后房间未正确移除：%v", removed)
	}
}
