package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/df-mc/go-xsapi/v2/mpsd"
	"github.com/sandertv/gophertunnel/minecraft/auth"
)

type activityInfo struct {
	worldInfo
	BroadcastSetting *int
	Joinability      string
}

func logActivityPolicy(info *mpsd.ActivityHandleRelatedInfo) {
	if info == nil || (info.Visibility == "" && info.JoinRestriction == "" && !info.Closed) {
		fmt.Println("[活动] Xbox 未提供可见性和加入限制，无法确认是否公开。")
		return
	}
	fmt.Printf("[活动] Xbox 会话 Visibility=%q，JoinRestriction=%q，Closed=%t。\n", info.Visibility, info.JoinRestriction, info.Closed)
	if strings.EqualFold(info.JoinRestriction, mpsd.SessionRestrictionFollowed) {
		fmt.Println("[活动] 无预留名额的远程玩家需要至少一名现有会话成员关注。")
	}
}

// 摘要可能缺少世界信息。只查询 Xbox 给当前账号返回的这条活动，不能用大厅数据代替核对。
func (a *account) activityDetails(ctx context.Context, item *mpsd.ActivityHandle) (activityInfo, error) {
	var info activityInfo
	logActivityPolicy(item.RelatedInfo)
	if json.Unmarshal(item.CustomProperties, &info) == nil && info.OwnerID != "" &&
		info.WorldName != "" && info.Protocol != 0 && len(info.SupportedConnections) > 0 {
		return info, nil
	}
	fmt.Println("[活动] 世界摘要不完整，正在通过当前 Xbox 活动读取会话详情。")
	// XblMultiplayerGetSessionByHandleAsync 与 go-xsapi 的 Join 使用同一个活动句柄。
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, item.URL().JoinPath("session").String(), nil)
	if err != nil {
		return activityInfo{}, errors.New("无法创建 Xbox 活动详情请求")
	}
	req.Header.Set("x-xbl-contract-version", "107") // 与 go-xsapi v2.0.3 的 MPSD 版本一致。
	resp, err := a.xbox.HTTPClient().Do(req)
	if err != nil {
		return activityInfo{}, xboxError("读取 Xbox 活动的会话详情", err)
	}
	defer resp.Body.Close()
	switch resp.StatusCode {
	case http.StatusOK:
	case http.StatusForbidden:
		return activityInfo{}, errors.New("Xbox 拒绝当前账号读取该活动的会话详情（HTTP 403），无法核对世界，未申请加入该会话")
	default:
		return activityInfo{}, fmt.Errorf("读取 Xbox 活动的会话详情失败（HTTP %d）", resp.StatusCode)
	}
	var desc mpsd.SessionDescription
	if json.NewDecoder(resp.Body).Decode(&desc) != nil {
		return activityInfo{}, errors.New("无法解析 Xbox 活动的会话详情")
	}
	var detail activityInfo
	if desc.Properties == nil || json.Unmarshal(desc.Properties.Custom, &detail) != nil || detail.OwnerID == "" || detail.Protocol == 0 {
		return activityInfo{}, errors.New("Xbox 返回了活动，但没有足够的世界信息可核对，未加入会话")
	}
	if desc.Properties.System != nil && desc.Constants != nil && desc.Constants.System != nil {
		item.RelatedInfo = &mpsd.ActivityHandleRelatedInfo{
			Closed:          desc.Properties.System.Closed,
			JoinRestriction: desc.Properties.System.JoinRestriction,
			Visibility:      desc.Constants.System.Visibility,
		}
		fmt.Printf("[活动] 详情 ReadRestriction=%q。\n", desc.Properties.System.ReadRestriction)
		logActivityPolicy(item.RelatedInfo)
	}
	return detail, nil
}

// 只向 Xbox 查询所选房主对测试账号可见的游戏活动，不从大厅接收会话链接。
func (a *account) joinActivity(ctx context.Context, r room, hostID uint64) (*worldSession, error) {
	ctx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()
	me := a.xbox.UserInfo()
	tag := strings.TrimSpace(r.HostName)
	fmt.Printf("[活动] 测试账号 %q，正在查找房主 %q 的 Xbox 游戏活动。\n", me.GamerTag, tag)
	if tag == "" {
		return nil, errors.New("请指定房主的 Xbox 玩家代号")
	}
	users, err := a.xbox.Social().Search(ctx, tag)
	if err != nil {
		return nil, xboxError("查询房主 Xbox 玩家代号", err)
	}
	var owner string
	for _, u := range users {
		if !strings.EqualFold(u.GamerTag, tag) && !strings.EqualFold(u.UniqueModernGamerTag, tag) {
			continue
		}
		if owner != "" && owner != u.XUID {
			return nil, errors.New("房主玩家代号匹配到多个账号，请使用完整 Xbox 玩家代号")
		}
		owner = u.XUID
	}
	if owner == "" {
		return nil, errors.New("未匹配到房主 Xbox 玩家代号，大厅使用昵称时可通过 -activity -gamertag 指定完整 Xbox 玩家代号")
	}
	if owner == me.XUID {
		return nil, errors.New("房主与测试账号相同，请使用不同的 Xbox 账号")
	}
	activities, err := a.xbox.MPSD().ActivitiesForUsers(ctx, auth.ServiceConfigID, []string{owner})
	if err != nil {
		return nil, xboxError("查询房主的 Xbox 游戏活动", err)
	}
	var selected *mpsd.ActivityHandle
	var found, matchedWorld bool
	var selectedInfo activityInfo
	var detailErr error
	for i := range activities {
		item := &activities[i]
		ref := item.SessionReference
		if item.OwnerXUID != owner || ref.ServiceConfigID != auth.ServiceConfigID || !strings.EqualFold(ref.TemplateName, "MinecraftLobby") || item.ID == [16]byte{} {
			continue
		}
		found = true
		info, err := a.activityDetails(ctx, item)
		if err != nil {
			detailErr = err
			continue
		}
		if !info.matchesRoom(r, owner) {
			continue
		}
		matchedWorld = true
		if !info.hasHost(hostID) {
			continue
		}
		if selected != nil && selected.SessionReference != ref {
			return nil, errors.New("同一房间匹配到多个 Xbox 会话，无法确定当前世界")
		}
		if selected == nil || item.CreateTime.After(selected.CreateTime) {
			selected = item
			selectedInfo = info
		}
	}
	switch {
	case !found:
		return nil, errors.New("Xbox 没有向测试账号返回房主的基岩版世界活动，可能未发布或对此账号不可见。请对照房主收到大厅授权时的 Joinability")
	case selected == nil && detailErr != nil:
		return nil, detailErr
	case !matchedWorld:
		return nil, errors.New("Xbox 已返回活动，但未能匹配房主、世界名称和协议，未加入会话")
	case selected == nil:
		return nil, errors.New("Xbox 世界没有与大厅房主 NetherNet ID 一致的活动，未加入会话")
	}
	if selectedInfo.BroadcastSetting != nil {
		fmt.Printf("[活动] 世界广播 BroadcastSetting=%d。\n", *selectedInfo.BroadcastSetting)
	}
	if selectedInfo.Joinability != "" {
		fmt.Printf("[活动] Xbox 大厅 Joinability=%q。\n", selectedInfo.Joinability)
	}
	if info := selected.RelatedInfo; info != nil {
		if strings.EqualFold(info.Visibility, "full") {
			return nil, errors.New("Xbox 会话已满，未发送玩家登录包")
		}
		if info.Closed || strings.EqualFold(info.Visibility, "private") || strings.EqualFold(info.Visibility, "visible") {
			return nil, errors.New("Xbox 会话未开放直接加入，未发送玩家登录包")
		}
	}
	fmt.Println("[活动] 正在通过 Xbox 申请加入所选世界。")
	session, err := a.xbox.MPSD().Join(ctx, selected.ID, mpsd.JoinConfig{})
	if err != nil {
		return nil, xboxError("通过 Xbox 活动加入多人会话", err)
	}
	return &worldSession{Session: session, owner: owner, guest: me.XUID}, nil
}
