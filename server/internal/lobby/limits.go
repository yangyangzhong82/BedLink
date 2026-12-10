package lobby

import "time"

// 每个桶由所属连接的读协程独占，中心服的 TURN 桶由 Hub.mu 保护。
type tokenBucket struct {
	last   time.Time
	tokens float64
}

func (b *tokenBucket) allow(now time.Time, rate, burst, cost float64) bool {
	if b.last.IsZero() {
		b.tokens = burst
	} else {
		b.tokens = min(burst, b.tokens+now.Sub(b.last).Seconds()*rate)
	}
	b.last = now
	if b.tokens < cost {
		return false
	}
	b.tokens -= cost
	return true
}

type requestLimits struct {
	frames, bytes, list, update, signal, control tokenBucket
}

func (l *requestLimits) allowRequest(now time.Time, kind string) bool {
	switch kind {
	case "room.list":
		return l.list.allow(now, 0.5, 2, 1)
	case "room.update":
		return l.update.allow(now, 2, 4, 1)
	case "signal.send":
		return l.signal.allow(now, 32, 32, 1)
	default:
		return l.control.allow(now, 2, 8, 1)
	}
}
