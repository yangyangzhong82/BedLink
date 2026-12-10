package lobby

import (
	"fmt"
	"net/http"
	"net/url"
	"strings"
)

func parseOrigin(value string) *url.URL {
	origin, err := url.Parse(value)
	if err != nil || (origin.Scheme != "http" && origin.Scheme != "https") || origin.Hostname() == "" ||
		!strings.EqualFold(value, origin.Scheme+"://"+origin.Host) || strings.Contains(origin.Host, "*") {
		return nil
	}
	return origin
}

func originPolicy(values []string) (func(*http.Request) bool, error) {
	allowed := make(map[string]bool, len(values))
	for i, value := range values {
		origin := parseOrigin(strings.TrimSpace(value))
		if origin == nil {
			return nil, fmt.Errorf("allowedOrigins[%d] must be an HTTP(S) origin without a path or wildcard", i)
		}
		allowed[strings.ToLower(origin.String())] = true
	}
	return func(r *http.Request) bool {
		origins := r.Header.Values("Origin")
		switch len(origins) {
		case 0:
			return true
		case 1:
			origin := parseOrigin(origins[0])
			return origin != nil && (strings.EqualFold(origin.Host, r.Host) || allowed[strings.ToLower(origin.String())])
		default:
			return false
		}
	}, nil
}
