//go:build !windows

package main

import "golang.org/x/oauth2"

// 没有 Windows DPAPI 时沿用每次授权的流程，不将令牌明文落盘。
func loadToken() (*oauth2.Token, error) { return nil, nil }
func saveToken(*oauth2.Token) error     { return nil }
