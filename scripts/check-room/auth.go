package main

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"encoding/json"
	"errors"
	"fmt"
	"log/slog"
	"net"
	"os"
	"strings"
	"time"

	"github.com/df-mc/go-nethernet"
	"github.com/df-mc/go-playfab/v2"
	"github.com/df-mc/go-xsapi/v2"
	"github.com/df-mc/go-xsapi/v2/xal"
	"github.com/df-mc/go-xsapi/v2/xal/sisu"
	"github.com/sandertv/gophertunnel/minecraft/auth"
	"github.com/sandertv/gophertunnel/minecraft/protocol"
	"github.com/sandertv/gophertunnel/minecraft/service"
	"golang.org/x/oauth2"
)

type account struct {
	xbox   *xsapi.Client
	client *playfab.Client
	env    *service.AuthorizationEnvironment
}

func (a *account) close() {
	a.client.Close()
	a.xbox.Close()
}

func loginToken(ctx context.Context) (*oauth2.Token, error) {
	cached, err := loadToken()
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		fmt.Fprintln(os.Stderr, "[提示] 无法读取本地登录凭据，请重新授权。")
	}
	if cached.Valid() {
		fmt.Println("使用本地保存的微软登录凭据。")
		return cached, nil
	}

	var live *oauth2.Token
	if cached != nil && cached.RefreshToken != "" {
		fmt.Println("正在刷新微软登录凭据…")
		live, err = auth.RefreshTokenSource(cached).Token()
		if err != nil {
			var oauthErr *oauth2.RetrieveError
			if !errors.As(err, &oauthErr) || (oauthErr.ErrorCode != "invalid_grant" && oauthErr.ErrorCode != "interaction_required") {
				return nil, errors.New("刷新微软登录凭据失败，请稍后重试。已保留本地凭据")
			}
			fmt.Println("微软授权已失效，需要重新登录。")
		} else if live.RefreshToken == "" {
			live.RefreshToken = cached.RefreshToken
		}
	}
	if live == nil {
		fmt.Println("请按提示在微软页面登录自己的账号，授权码不要发给他人。")
		live, err = auth.RequestLiveTokenContext(ctx, os.Stdout)
		if err != nil {
			return nil, errors.New("微软登录未完成，请检查网络和授权码是否过期")
		}
	}
	if err := saveToken(live); err != nil {
		fmt.Fprintln(os.Stderr, "[提示] 未能保存微软登录凭据，下次可能需要重新授权：", err)
	}
	return live, nil
}

// 登录放在申请入房之前，避免用户在浏览器确认时占用名额或耗尽建连超时。
func loginAccount(usesSession bool) (*account, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Minute)
	defer cancel()
	live, err := loginToken(ctx)
	if err != nil {
		return nil, err
	}

	fmt.Println("正在向 Minecraft 申请本次连接的联机身份…")
	ctx, stop := context.WithTimeout(ctx, 45*time.Second)
	defer stop()
	discovery, err := service.Discover(ctx, service.ApplicationTypeMinecraftPE, protocol.CurrentVersion)
	if err != nil {
		return nil, fmt.Errorf("查询 Minecraft 联机服务失败，%w", err)
	}
	var env service.AuthorizationEnvironment
	if err := discovery.Environment(&env); err != nil {
		return nil, fmt.Errorf("读取 Minecraft 授权服务配置失败，%w", err)
	}
	session := auth.ContextSession(ctx, auth.RefreshTokenSource(live))
	config := xsapi.ClientConfig{RTAMode: xsapi.RTADisabled}
	if usesSession {
		// 仅加入 Xbox 会话时连接 RTA。库的底层错误可能包含完整邀请或会话地址。
		config.RTAMode = xsapi.RTALazy
		config.Logger = slog.New(slog.DiscardHandler)
	}
	xbox, err := config.New(ctx, session)
	if err != nil {
		return nil, xboxLoginError(err)
	}
	client, err := playfab.LoginWithXbox(ctx, env.PlayFabTitleID, xbox, playfab.ClientConfig{})
	if err != nil {
		xbox.Close()
		return nil, errors.New("Minecraft PlayFab 登录失败，请确认该账号已在基岩版中登录过")
	}
	return &account{xbox: xbox, client: client, env: &env}, nil
}

// Xbox 错误可能包含授权头或带签名的 URL，只输出已知原因和数字错误码。
func xboxLoginError(err error) error {
	var signup *sisu.AccountCreationRequiredError
	var code sisu.ErrorCode
	var status *xal.StatusError
	var oauthErr *oauth2.RetrieveError
	var dns *net.DNSError
	var cert *tls.CertificateVerificationError
	var network net.Error
	var syntax *json.SyntaxError

	hasStatus := errors.As(err, &status)
	if errors.As(err, &code) || errors.As(err, &signup) {
		if signup != nil {
			code = sisu.ErrorCodeAccountCreationRequired
		}
		reason := map[sisu.ErrorCode]string{
			sisu.ErrorCodeAccountCreationRequired:            "此微软账号未关联 Xbox 玩家档案，请先在 Xbox 应用中完成注册",
			sisu.ErrorCodeAccountSuspended:                   "账号已被暂停使用 Xbox 服务",
			sisu.ErrorCodeParentallyRestricted:               "家长控制限制了在线功能",
			sisu.ErrorCodeTermsOfUseNotAccepted:              "请先登录微软账号并接受使用条款",
			sisu.ErrorCodeCountryNotAuthorized:               "账号所在地区不支持 Xbox 服务",
			sisu.ErrorCodeAgeVerificationRequired:            "请先完成微软账号年龄验证",
			sisu.ErrorCodeScreenTimeExceeded:                 "已达到家长设置的使用时间限制",
			sisu.ErrorCodeChildNotInFamily:                   "需要监护人将此账号加入家庭组",
			sisu.ErrorCodeAccountNameChangeRequired:          "请先更新 Xbox 玩家代号",
			sisu.ErrorCodeSignInCountByDeviceTypeExceeded:    "此类设备的登录数量已达上限",
			sisu.ErrorCodeTitleSinglePointOfPresenceViolated: "该账号已在另一台设备登录此游戏",
		}[code]
		if reason == "" {
			reason = "Xbox 未批准本次授权"
		}
		detail := fmt.Sprintf("X-Err 0x%08X", uint32(code))
		if hasStatus {
			detail = fmt.Sprintf("HTTP %d，%s", status.StatusCode, detail)
		}
		return fmt.Errorf("Xbox 登录失败（%s）：%s", detail, reason)
	}

	switch {
	case errors.As(err, &oauthErr) && (oauthErr.ErrorCode == "invalid_grant" || oauthErr.ErrorCode == "interaction_required"):
		return errors.New("Xbox 登录失败：微软授权需要重新确认，请重新登录")
	case hasStatus:
		reason := "Xbox 授权请求未成功"
		switch {
		case status.StatusCode == 401 || status.StatusCode == 403:
			reason = "Xbox 拒绝了本次授权，未返回具体账号原因"
		case status.StatusCode == 429:
			reason = "请求过于频繁，请稍后再试"
		case status.StatusCode >= 500:
			reason = "授权服务暂时异常，请稍后再试"
		}
		return fmt.Errorf("Xbox 登录失败（HTTP %d）：%s", status.StatusCode, reason)
	case errors.Is(err, context.DeadlineExceeded) || errors.As(err, &network) && network.Timeout():
		return errors.New("Xbox 登录超时，请检查网络后重试")
	case errors.As(err, &dns):
		return errors.New("Xbox 登录失败：无法解析服务域名，请检查 DNS")
	case errors.As(err, &cert):
		return errors.New("Xbox 登录失败：TLS 证书验证未通过，请检查系统时间和网络代理")
	case errors.As(err, &network):
		return errors.New("Xbox 登录失败：无法连接授权服务，请检查网络和代理")
	case err.Error() == "xsapi: authorization token does not claim XUID":
		return errors.New("Xbox 登录失败：授权结果缺少玩家 ID（XUID）")
	case errors.As(err, &syntax),
		strings.HasSuffix(err.Error(), "xal/sisu: invalid authorization response"),
		strings.HasSuffix(err.Error(), "xal/sisu: invalid XSTS token data"):
		return errors.New("Xbox 登录失败：授权服务返回的数据格式异常或不完整")
	default:
		return errors.New("Xbox 登录失败：未能取得 Xbox 授权（XSTS），未识别到具体错误码")
	}
}

func (a *account) handshakeIdentity() (*nethernet.Identity, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 45*time.Second)
	defer cancel()

	// 联机身份只绑定本次握手生成的临时密钥，不读取游戏的登录数据。
	key, err := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	if err != nil {
		return nil, err
	}
	token, err := a.env.MultiplayerToken(ctx, a.env.TokenSource(a.client, service.TokenConfig{}), &key.PublicKey)
	if err != nil {
		return nil, errors.New("Minecraft 未签发联机身份，请检查网络和账号的多人游戏权限")
	}
	return &nethernet.Identity{PrivateKey: key, Token: token, Domain: a.env.Issuer.JoinPath().String()}, nil
}
