package main

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"strconv"
	"strings"
	"time"

	"github.com/df-mc/go-nethernet"
	"github.com/pion/webrtc/v4"
	"github.com/sandertv/gophertunnel/minecraft/protocol"
)

// 一次测房只拨号一次，信令订阅与这条大厅连接同时结束。
type guest struct {
	*lobby
	ctx    context.Context
	cancel context.CancelCauseFunc
	host   uint64
	signed bool
	ice    nethernet.Credentials
}

func (g *guest) NetworkID() string                                           { return strconv.FormatUint(g.id, 10) }
func (g *guest) Context() context.Context                                    { return g.ctx }
func (g *guest) PongData([]byte)                                             {}
func (g *guest) Credentials(context.Context) (*nethernet.Credentials, error) { return &g.ice, nil }

func (g *guest) Signal(ctx context.Context, s *nethernet.Signal) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	return g.send("signal.send", fields{
		"roomId": g.roomID, "from": g.id, "to": g.host, "messageId": rand.Text(), "data": s.String(),
	})
}

func (g *guest) Notify(n nethernet.Notifier) func() {
	go func() {
		for g.ctx.Err() == nil {
			t, p, err := g.read()
			if err != nil {
				g.cancel(err)
				return
			}
			if t != "signal.deliver" || p.RoomID != g.roomID || p.From != g.host || p.To != g.id {
				continue
			}
			s := nethernet.Signal{NetworkID: strconv.FormatUint(g.host, 10)}
			if err := s.UnmarshalText([]byte(p.Data)); err != nil {
				g.cancel(fmt.Errorf("房主信令解析失败，%w", err))
				return
			}
			if n.NotifySignal(&s) {
				switch s.Type {
				case nethernet.SignalTypeAnswer:
					fmt.Println("[3/4] 已收到房主 CONNECTRESPONSE，正在建立数据通道")
				case nethernet.SignalTypeError:
					if s.Data == strconv.Itoa(nethernet.ErrorCodeIdentityNotAllowed) {
						if g.signed {
							fmt.Println("房主仍拒绝了已登录的测试身份（37）。本次未能确认同账号可连接。")
						} else {
							fmt.Println("房主拒绝了匿名客机（37）。请在选择房间后输入 y，或使用 -login 登录测房。")
						}
					} else {
						fmt.Printf("房主返回 CONNECTERROR %q\n", s.Data)
					}
				}
			}
		}
	}()
	return func() { g.cancel(nil) }
}

func (g *guest) heartbeat() {
	tick := time.NewTicker(5 * time.Second)
	defer tick.Stop()
	for {
		select {
		case <-g.ctx.Done():
			return
		case <-tick.C:
			if err := g.send("ping", fields{"clientTs": time.Now().UnixMilli()}); err != nil {
				g.cancel(err)
				return
			}
		}
	}
}

func checkRoom(url string, r room, relay bool, mode testMode, input *bufio.Scanner) error {
	dialer := nethernet.Dialer{}
	limit := 25 * time.Second
	if mode.entersWorld() {
		if r.ProtocolVersion != protocol.CurrentProtocol {
			return fmt.Errorf("模拟进房支持协议 %d，房间协议为 %d。仍可使用 -login 测试握手", protocol.CurrentProtocol, r.ProtocolVersion)
		}
		switch mode {
		case joinWorld:
			fmt.Println("[模式 j] 直接模拟进房，不申请 Xbox 多人会话。测试免邀请加入请选 a。")
		case activityWorld:
			fmt.Println("[模式 a] 通过 Xbox 活动申请进房，不发送邀请。")
		case inviteWorld:
			fmt.Println("[模式 i] 接受房主的 Xbox 邀请后进房。")
		}
		fmt.Println("即将尝试玩家登录，同账号可能被拒绝或掉线。建议使用测试存档。")
		limit = 90 * time.Second
	}
	var user *account
	var session *worldSession
	parent := context.Background()
	if mode != anonymous {
		fmt.Println("联机身份将通过当前大厅发给所选房主，请只在可信大厅测试自己的房间。")
		var err error
		user, err = loginAccount(mode.usesSession())
		if err != nil {
			return err
		}
		defer user.close()
		if mode == inviteWorld {
			session, err = user.acceptInvite(r, input)
			if err != nil {
				return err
			}
			defer session.leave()
			parent = session.Context()
			if err := session.waitForAdmission(r); err != nil {
				return err
			}
		} else if mode == signedHandshake {
			dialer.Identity, err = user.handshakeIdentity()
			if err != nil {
				return err
			}
			fmt.Println("已取得 Minecraft 联机身份，准备进行 NetherNet 身份校验。")
		}
	}
	c, err := connect(url, r.MCVersion, r.ProtocolVersion)
	if err != nil {
		return fmt.Errorf("客机连接大厅失败，%w", err)
	}
	defer c.ws.Close()
	grant, err := c.join(r)
	if err != nil {
		return err
	}
	defer c.send("room.leave", fields{"roomId": r.RoomID})
	fmt.Printf("[2/4] 大厅已批准入房，已绑定客机 ID %d。\n", c.id)
	timeout, stop := context.WithTimeout(parent, limit)
	defer stop()
	ctx, cancel := context.WithCancelCause(timeout)
	defer cancel(nil)
	g := &guest{lobby: c, ctx: ctx, cancel: cancel, host: grant.HostNetherNetID, signed: mode != anonymous}
	// 活动必须核对大厅刚返回的房主 ID。等待 Xbox 时也要维持大厅连接。
	c.ws.SetReadDeadline(time.Time{})
	go g.heartbeat()
	if mode == activityWorld {
		session, err = user.joinActivity(ctx, r, g.host)
		if err != nil {
			return err
		}
		defer session.leave()
		stopWatch := context.AfterFunc(session.Context(), func() { cancel(errors.New("Xbox 多人会话已关闭")) })
		defer stopWatch()
		if err := session.waitForAdmission(r); err != nil {
			return err
		}
	}
	var nonce string
	if session != nil {
		// 拨号前再次核对 Xbox 会话与大厅实际分配的房主 ID。
		nonce, err = session.loginNonce(r, grant.HostNetherNetID)
		if err != nil {
			return err
		}
		if nonce == "" {
			return errors.New("本次 Xbox 会话的入房授权已失效，已停止连接")
		}
		fmt.Println("[会话] 已确认 Xbox 世界和大厅指向同一房主连接。")
	}
	hasTURN := false
	for _, server := range grant.ICEServers {
		g.ice.ICEServers = append(g.ice.ICEServers, nethernet.ICEServer{
			URLs: server.URLs, Username: server.Username, Password: server.Credential,
		})
		for _, u := range server.URLs {
			scheme, _, _ := strings.Cut(u, ":")
			if scheme == "turn" || scheme == "turns" {
				hasTURN = true
			}
		}
	}
	if relay {
		if !hasTURN {
			return errors.New("本次入房未收到 TURN 配置，无法测试中继")
		}
		dialer.ICEGatherPolicy = webrtc.ICETransportPolicyRelay
		fmt.Println("本次客机只使用 TURN 中继。")
	}
	address := strconv.FormatUint(g.host, 10)
	if mode.entersWorld() {
		return simulateJoin(ctx, user, g, dialer, address, nonce)
	}
	conn, err := dialer.DialContext(ctx, address, g)
	if err != nil {
		if cause := context.Cause(ctx); cause != nil && !errors.Is(cause, context.Canceled) {
			err = cause
		}
		return fmt.Errorf("NetherNet 建连失败，%w", err)
	}
	defer conn.Close()
	fmt.Println("[4/4] 数据通道已建立，正在等待游戏返回网络设置")
	return requestSettings(ctx, conn, r.ProtocolVersion)
}

func requestSettings(ctx context.Context, conn *nethernet.Conn, protocol int) error {
	// NetherNet 批次没有 RakNet 头。登录前未启用压缩，包长度和 ID 均为 VarUInt。
	const requestNetworkSettings = 193
	packet := binary.AppendUvarint(nil, requestNetworkSettings)
	packet = binary.BigEndian.AppendUint32(packet, uint32(protocol))
	batch := binary.AppendUvarint(nil, uint64(len(packet)))
	if _, err := conn.Write(append(batch, packet...)); err != nil {
		return fmt.Errorf("发送 RequestNetworkSettings 失败，%w", err)
	}
	// go-nethernet 不支持 SetReadDeadline，超时交给调用方关闭连接。
	result := make(chan error, 1)
	go func() {
		reply, err := conn.ReadPacket()
		if err == nil {
			err = parseSettings(reply)
		}
		result <- err
	}()
	select {
	case err := <-result:
		if err != nil {
			return fmt.Errorf("游戏握手失败，%w", err)
		}
		return nil
	case <-ctx.Done():
		return fmt.Errorf("未收到游戏网络设置，%w", context.Cause(ctx))
	}
}

func parseSettings(batch []byte) error {
	const networkSettings = 143
	length, n := binary.Uvarint(batch)
	if n <= 0 || length > uint64(len(batch)-n) {
		return errors.New("游戏回复的包长度无效")
	}
	packet := batch[n : n+int(length)]
	header, n := binary.Uvarint(packet)
	if n <= 0 {
		return errors.New("游戏回复缺少包头")
	}
	switch id := header & 0x3ff; id {
	case networkSettings:
		// 压缩阈值、算法、限流开关、限流阈值和限流系数合计 10 字节。
		if len(packet)-n < 10 {
			return errors.New("NetworkSettings 内容不完整")
		}
		return nil
	case 2:
		return errors.New("房主返回 PlayStatus，请检查游戏协议版本")
	case 5:
		return errors.New("房主返回 Disconnect，游戏拒绝了本次握手")
	default:
		return fmt.Errorf("预期 NetworkSettings，收到包 ID %d", id)
	}
}
