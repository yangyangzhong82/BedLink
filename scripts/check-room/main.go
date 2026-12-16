package main

import (
	"bufio"
	"errors"
	"flag"
	"fmt"
	"os"
	"strconv"
	"strings"
)

const localURL = "ws://127.0.0.1:8080/ws"

type testMode int

const (
	anonymous testMode = iota
	signedHandshake
	joinWorld
	activityWorld
	inviteWorld
)

func (m testMode) usesSession() bool { return m == activityWorld || m == inviteWorld }
func (m testMode) entersWorld() bool { return m == joinWorld || m.usesSession() }

func configuredMode(value string) (testMode, error) {
	switch strings.ToLower(strings.TrimSpace(value)) {
	case "", "anonymous":
		return anonymous, nil
	case "login":
		return signedHandshake, nil
	case "join":
		return joinWorld, nil
	case "activity":
		return activityWorld, nil
	case "invite":
		return inviteWorld, nil
	default:
		return anonymous, fmt.Errorf("mode 无效，支持 anonymous、login、join、activity、invite")
	}
}

func main() {
	url := flag.String("url", "", "大厅 WebSocket 地址，优先于 check-room.json")
	id := flag.String("room", "", "房间 ID，留空使用配置或从大厅列表选择")
	login := flag.Bool("login", false, "通过微软登录取得联机身份，适用于错误 37")
	join := flag.Bool("join", false, "使用微软账号发送玩家登录包，等待生成后退出。可能导致同账号掉线")
	activity := flag.Bool("activity", false, "通过所选房主对本账号可见的 Xbox 游戏活动申请进房，无需发送邀请")
	hostTagFlag := flag.String("gamertag", "", "活动模式下指定房主的 Xbox 玩家代号，默认使用大厅显示名")
	invite := flag.Bool("invite", false, "确认所选房主的 Xbox 游戏邀请，加入会话后尝试进世界")
	relayFlag := flag.Bool("relay", false, "仅通过大厅配置的 TURN 中继连接")
	directFlag := flag.Bool("direct", false, "强制直连诊断，双方过滤 relay 候选并记录 ICE 候选对")
	flag.Parse()

	input := bufio.NewScanner(os.Stdin)
	interactive := len(os.Args) == 1
	if interactive {
		fmt.Println("BedLink 单人测房")
	}
	if (*activity && *invite) || ((*invite || *activity) && (*join || *login)) {
		fmt.Fprintln(os.Stderr, "-activity 和 -invite 为独立模式，请勿互相组合或与 -join、-login 同时使用。")
		os.Exit(1)
	}
	cfg, err := loadConfig(*url, interactive, input)
	if err == nil {
		mode, modeErr := configuredMode(cfg.Mode)
		err = modeErr
		if err == nil {
			provided := make(map[string]bool)
			flag.Visit(func(value *flag.Flag) { provided[value.Name] = true })
			if provided["activity"] || provided["invite"] || provided["join"] || provided["login"] {
				mode = anonymous
				if *activity {
					mode = activityWorld
				} else if *invite {
					mode = inviteWorld
				} else if *join {
					mode = joinWorld
				} else if *login {
					mode = signedHandshake
				}
			}
			relay, direct, strategyErr := connectionStrategy(cfg.ConnectionStrategy)
			err = strategyErr
			if provided["relay"] || provided["direct"] {
				relay, direct = *relayFlag, *directFlag
			}
			if err == nil && relay && direct {
				err = errors.New("connectionStrategy 不能同时设为 directOnly 和 relayOnly")
			}
			if err == nil {
				roomID := cfg.RoomID
				if *id != "" {
					roomID = *id
				}
				hostTag := cfg.HostGamertag
				if strings.TrimSpace(*hostTagFlag) != "" {
					hostTag = *hostTagFlag
				}
				modeName := [...]string{"anonymous", "login", "join", "activity", "invite"}[mode]
				strategyName := "auto"
				if direct {
					strategyName = "directOnly"
				} else if relay {
					strategyName = "relayOnly"
				}
				fmt.Printf("测试设置 room=%q mode=%s connectionStrategy=%s\n", roomID, modeName, strategyName)
				fmt.Println("大厅地址：", cfg.URL)
				err = run(cfg.URL, roomID, relay, direct, mode, input, strings.TrimSpace(hostTag))
			}
		}
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "[未通过]", err)
	}
	if interactive {
		fmt.Print("按回车键退出。")
		input.Scan()
	}
	if err != nil {
		os.Exit(1)
	}
}

func run(url, id string, relay, direct bool, mode testMode, input *bufio.Scanner, hostTag string) error {
	rooms, err := listRooms(url)
	if err != nil {
		return fmt.Errorf("读取大厅房间列表失败，%w", err)
	}
	target, err := chooseRoom(rooms, id, input)
	if err != nil {
		return err
	}
	fmt.Printf("[1/4] 已找到 %q，房主 %q，游戏版本 %s，协议 %d\n", target.RoomName, target.HostName, target.MCVersion, target.ProtocolVersion)
	if mode == anonymous && id == "" {
		fmt.Print("选择测试方式：回车 匿名握手，y 微软登录握手，a 通过 Xbox 活动免邀请进房，j 直接模拟进房，i 接受 Xbox 邀请后模拟进房\n> ")
		if input.Scan() {
			switch strings.ToLower(strings.TrimSpace(input.Text())) {
			case "a":
				mode = activityWorld
			case "i":
				mode = inviteWorld
			case "j":
				mode = joinWorld
			case "y":
				mode = signedHandshake
			case "":
			default:
				return errors.New("请输入 y、a、j、i 或直接回车")
			}
		}
	}
	if mode == activityWorld && hostTag != "" {
		target.HostName = hostTag
	}
	if err := checkRoom(url, target, relay, direct, mode, input); err != nil {
		return err
	}
	if mode.entersWorld() {
		fmt.Println("[通过] 已收到玩家生成通知并发送初始化确认，测试客机已退出。")
	} else {
		fmt.Println("[通过] 房主已返回 NetworkSettings。游戏握手通过，未发送玩家登录包或加载世界。")
	}
	return nil
}

func chooseRoom(rooms []room, id string, input *bufio.Scanner) (room, error) {
	if id != "" {
		for _, r := range rooms {
			if r.RoomID == id {
				return r, nil
			}
		}
		return room{}, fmt.Errorf("大厅中没有 ID 为 %q 的房间", id)
	}
	if len(rooms) == 0 {
		return room{}, errors.New("大厅里没有房间，请检查大厅地址并在游戏里发布房间")
	}
	for i, r := range rooms {
		fmt.Printf("%d. %q  房主 %q  %d/%d  ID %s\n", i+1, r.RoomName, r.HostName, r.CurrentPlayers, r.MaxPlayers, r.RoomID)
	}
	fmt.Print("请输入自己房间的序号\n> ")
	if !input.Scan() {
		return room{}, errors.New("未选择房间")
	}
	n, err := strconv.Atoi(strings.TrimSpace(input.Text()))
	if err != nil || n < 1 || n > len(rooms) {
		return room{}, errors.New("房间序号无效")
	}
	return rooms[n-1], nil
}
