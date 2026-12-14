package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"time"

	"github.com/df-mc/go-xsapi/v2/mpsd"
	"github.com/df-mc/go-xsapi/v2/notification"
	"github.com/sandertv/gophertunnel/minecraft/auth"
)

// 只使用 Xbox 向当前账号提供的活动或邀请，大厅仅用于核对世界和连接目标。
type worldSession struct {
	*mpsd.Session
	owner, guest string
}

func (a *account) acceptInvite(r room, input *bufio.Scanner) (*worldSession, error) {
	me := a.xbox.UserInfo()
	fmt.Printf("[邀请] 测试账号 %q。请使用和房主不同的账号。\n", me.GamerTag)
	fmt.Printf("房主的 Xbox 玩家代号（大厅昵称与 Xbox 不同时请手动填写，回车使用 %q）\n> ", r.HostName)
	if !input.Scan() {
		return nil, errors.New("未确认邀请人")
	}
	host := strings.TrimSpace(input.Text())
	if host == "" {
		host = strings.TrimSpace(r.HostName)
	}
	if host == "" || strings.EqualFold(host, me.GamerTag) || strings.EqualFold(host, me.UniqueModernGamerTag) {
		return nil, errors.New("请指定与测试账号不同的房主 Xbox 玩家代号")
	}
	fmt.Printf("[邀请] 请房主 %q 在游戏中邀请 %q，最多等待 2 分钟。\n", host, me.GamerTag)
	action, err := a.waitInvite(host)
	if err != nil {
		return nil, err
	}
	fmt.Printf("[邀请] 收到 %q 于 %s 发来的 Minecraft 邀请，接受并测试房间 %q？[y/N]\n> ", host, action.Timestamp.Local().Format("15:04:05"), r.RoomName)
	if !input.Scan() || !strings.EqualFold(strings.TrimSpace(input.Text()), "y") {
		return nil, errors.New("已取消，未加入 Xbox 会话")
	}
	if !time.Now().Before(action.LaunchInfo.ExpirationTime) {
		return nil, errors.New("邀请已过期，请房主重新发送")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	s, err := a.xbox.MPSD().Join(ctx, action.LaunchInfo.HandleID, mpsd.JoinConfig{})
	if err != nil {
		return nil, xboxError("加入 Xbox 多人会话", err)
	}
	return &worldSession{Session: s, owner: action.Actor.ID, guest: me.XUID}, nil
}

func (a *account) waitInvite(host string) (*notification.GameInviteAction, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Minute)
	defer cancel()
	filter := notification.InboxFilter{
		SubscriptionCategories: []string{notification.SubscriptionCategoryMultiplayer},
		SubscriptionTypes:      []string{notification.SubscriptionTypeGameInvite},
	}
	// 选房前刚发出的邀请也可用；忽略收件箱里更早的邀请。
	cutoff := time.Now().Add(-2 * time.Minute)
	tick := time.NewTicker(5 * time.Second)
	defer tick.Stop()
	for {
		items, err := a.xbox.Notification().Inbox(ctx, filter)
		if err != nil {
			return nil, xboxError("读取 Xbox 游戏邀请", err)
		}
		var latest *notification.GameInviteAction
		for _, item := range items {
			invite, ok := item.(*notification.GameInvite)
			if !ok {
				continue
			}
			for _, action := range invite.Actions {
				actor := action.Actor
				if actor.Type != notification.ActorTypeUser || actor.ID == "" || actor.ID == a.xbox.UserInfo().XUID ||
					!(strings.EqualFold(actor.ClassicGamerTag, host) || strings.EqualFold(actor.UniqueModernGamerTag, host)) {
					continue
				}
				launch := action.LaunchInfo
				if action.Timestamp.Before(cutoff) || !time.Now().Before(launch.ExpirationTime) || launch.HandleID == [16]byte{} {
					continue
				}
				if isBedrockInvite(invite.Options.Location.ID, launch) && (latest == nil || action.Timestamp.After(latest.Timestamp)) {
					latest = &action
				}
			}
		}
		if latest != nil {
			return latest, nil
		}
		select {
		case <-ctx.Done():
			return nil, fmt.Errorf("未收到 %q 的有效 Minecraft 邀请。请核对玩家代号和账号邀请权限", host)
		case <-tick.C:
		}
	}
}

func isBedrockInvite(title string, launch notification.GameInviteLaunchInfo) bool {
	windows, mobile := fmt.Sprint(auth.Win32Config.TitleID), fmt.Sprint(auth.AndroidConfig.TitleID)
	if title == windows || title == mobile {
		return true
	}
	for _, game := range launch.GameTypes {
		if game.TitleID == windows || game.TitleID == mobile {
			return true
		}
	}
	return false
}

// RTA 更新缓存后通知等待者。连续的变更只需要读取一次最新快照。
type sessionUpdates chan struct{}

func (updates sessionUpdates) HandleSessionChange(*mpsd.Session) {
	select {
	case updates <- struct{}{}:
	default:
	}
}

// 等待游戏自动确认当前账号加入世界。
func (s *worldSession) waitForAdmission(r room) error {
	ref := s.Reference()
	if ref.ServiceConfigID != auth.ServiceConfigID || !strings.EqualFold(ref.TemplateName, "MinecraftLobby") {
		return errors.New("所加入的 Xbox 会话不属于基岩版正式版多人世界")
	}
	fmt.Println("[会话] 已加入 Xbox 多人会话，正在等待游戏自动确认测试玩家。")
	updates := make(sessionUpdates, 1)
	s.Handle(updates)
	defer s.Handle(nil)
	timeout := time.NewTimer(30 * time.Second)
	defer timeout.Stop()
	for {
		nonce, err := s.loginNonce(r, 0)
		if err != nil {
			return err
		}
		if nonce != "" {
			return nil
		}
		select {
		case <-s.Context().Done():
			return errors.New("等待房主确认时 Xbox 会话已关闭")
		case <-timeout.C:
			return errors.New("已加入 Xbox 会话，但 30 秒内未收到房主给测试账号的登录确认")
		case <-updates:
		}
	}
}

// 活动预览只检查公开的世界信息，不读取登录数据。
type worldInfo struct {
	OwnerID              json.Number
	WorldName            string
	Protocol             int
	SupportedConnections []struct{ NetherNetID json.RawMessage }
}

func (w worldInfo) matchesRoom(r room, owner string) bool {
	return w.OwnerID.String() == owner && w.Protocol == r.ProtocolVersion && (r.WorldName == "" || w.WorldName == r.WorldName)
}

func (w worldInfo) hasHost(host uint64) bool {
	expected := strconv.FormatUint(host, 10)
	for _, conn := range w.SupportedConnections {
		if strings.Trim(string(conn.NetherNetID), `"`) == expected {
			return true
		}
	}
	return false
}

// 只使用已加入会话的测试账号本次获准的登录信息。
func (s *worldSession) loginNonce(r room, host uint64) (string, error) {
	var world struct {
		worldInfo
		Nonces map[string]string
	}
	data := s.Properties().Custom
	if len(data) == 0 {
		return "", nil
	}
	if err := json.Unmarshal(data, &world); err != nil {
		return "", errors.New("Xbox 返回的世界信息格式无法识别，已停止连接")
	}
	if s.owner == s.guest || !world.matchesRoom(r, s.owner) {
		return "", errors.New("Xbox 世界的房主、名称或协议与选中的大厅房间不一致")
	}
	if _, ok := s.MemberByXUID(s.guest); !ok {
		return "", nil
	}
	if host != 0 && !world.hasHost(host) {
		return "", errors.New("Xbox 世界没有公布与大厅一致的房主 NetherNet ID，未发送登录包")
	}
	return world.Nonces[s.guest], nil
}

func (s *worldSession) leave() {
	if err := s.Close(); err != nil {
		fmt.Println("[提示]", xboxError("退出 Xbox 多人会话", err))
	}
}

// SDK 的错误可能包含带邀请标识的 URL，只保留状态码和阶段。
var xboxStatus = regexp.MustCompile(`: ([45][0-9]{2}) `)

func xboxError(stage string, err error) error {
	if errors.Is(err, context.DeadlineExceeded) {
		return fmt.Errorf("%s超时", stage)
	}
	if status := xboxStatus.FindStringSubmatch(err.Error()); status != nil {
		return fmt.Errorf("%s失败（HTTP %s）", stage, status[1])
	}
	return fmt.Errorf("%s失败，请检查网络和 Xbox 多人游戏权限", stage)
}
