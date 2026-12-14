package main

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"encoding/binary"
	"errors"
	"fmt"
	"net"

	"github.com/df-mc/go-nethernet"
	"github.com/sandertv/gophertunnel/minecraft"
	"github.com/sandertv/gophertunnel/minecraft/protocol"
	"github.com/sandertv/gophertunnel/minecraft/protocol/packet"
)

// Login 需要带端口的服务器地址。信令地址写入 Login，底层连接仍以房主的 P2P ID 寻址。
type roomNetwork struct {
	minecraft.NetherNet
	hostID string
}

func (n roomNetwork) DialContext(ctx context.Context, _ string) (net.Conn, error) {
	return n.NetherNet.DialContext(ctx, n.hostID)
}

func (n roomNetwork) DialContextIdentity(ctx context.Context, _ string, token string, key *ecdsa.PrivateKey) (net.Conn, error) {
	return n.NetherNet.DialContextIdentity(ctx, n.hostID, token, key)
}

func simulateJoin(ctx context.Context, user *account, g *guest, transport nethernet.Dialer, address, nonce string) error {
	// 让协议库同时创建 NetherNet 身份和 Login，保证两者使用同一套连接密钥。
	network := roomNetwork{NetherNet: minecraft.NetherNet{Signaling: g, Dialer: transport}, hostID: address}
	client := minecraft.Dialer{
		XBLClient:     user.xbox,
		PlayFabClient: user.client,
		PacketFunc:    logJoinPacket,
	}
	client.ClientData.Nonce = nonce
	conn, err := client.DialContextNetwork(ctx, network, g.ws.RemoteAddr().String())
	if err != nil {
		// 原版可能只给断开码，不附带文字。保留能与房主日志对应的客机 ID。
		var disconnect minecraft.DisconnectError
		if errors.As(err, &disconnect) {
			if disconnect != "" {
				return fmt.Errorf("房主断开连接，消息 %q，客机 ID %d", string(disconnect), g.id)
			}
			return fmt.Errorf("房主未附带断开消息，请在房主日志中查找客机 ID %d", g.id)
		}
		if cause := context.Cause(ctx); cause != nil && !errors.Is(cause, context.Canceled) {
			err = cause
		}
		return fmt.Errorf("模拟进房失败，%w", err)
	}
	defer conn.Close()
	if err := conn.DoSpawnContext(ctx); err != nil {
		return fmt.Errorf("等待玩家生成失败，%w", err)
	}
	if err := conn.Flush(); err != nil {
		return fmt.Errorf("发送玩家初始化确认失败，%w", err)
	}
	fmt.Printf("已进入世界 %q，区块半径 %d。\n", conn.GameData().WorldName, conn.ChunkRadius())
	return nil
}

// 只记录进房阶段与状态码，避免输出 Login 中的身份数据。
func logJoinPacket(h packet.Header, data []byte, _, _ net.Addr) {
	switch h.PacketID {
	case packet.IDRequestNetworkSettings:
		fmt.Println("[4/4] 数据通道已建立，正在发送 RequestNetworkSettings")
	case packet.IDNetworkSettings:
		fmt.Println("← NetworkSettings")
	case packet.IDLogin:
		fmt.Println("→ Login，等待房主确认玩家登录")
	case packet.IDPlayStatus:
		if len(data) >= 4 {
			switch status := int32(binary.BigEndian.Uint32(data)); status {
			case packet.PlayStatusLoginSuccess:
				fmt.Println("← PlayStatus(LoginSuccess) 房主接受了登录")
			case packet.PlayStatusPlayerSpawn:
				fmt.Println("← PlayStatus(PlayerSpawn) 房主通知玩家生成")
			default:
				fmt.Printf("← PlayStatus(%d)\n", status)
			}
		}
	case packet.IDResourcePacksInfo:
		fmt.Println("← ResourcePacksInfo")
	case packet.IDResourcePackClientResponse:
		fmt.Println("→ ResourcePackClientResponse")
	case packet.IDStartGame:
		fmt.Println("← StartGame")
	case packet.IDRequestChunkRadius:
		fmt.Println("→ RequestChunkRadius")
	case packet.IDSetLocalPlayerAsInitialised:
		fmt.Println("→ SetLocalPlayerAsInitialised")
	case packet.IDDisconnect:
		var reason int32
		if protocol.Varint32(bytes.NewReader(data), &reason) == nil {
			switch reason {
			case packet.DisconnectReasonNotAllowed:
				fmt.Printf("← Disconnect(%d) NotAllowed，房主拒绝进房。请用第 2 步的客机 ID 对照房主日志，单凭该码无法确定原因。\n", reason)
			case packet.DisconnectReasonLoggedInOtherLocation:
				fmt.Printf("← Disconnect(%d) LoggedInOtherLocation，该账号已在其他位置登录。\n", reason)
			default:
				fmt.Printf("← Disconnect(%d)\n", reason)
			}
		}
	}
}
