// A WireGuard server for the tests, with an interface of its own on this
// machine, so that a browser here reaches the Mini through the tunnel. It
// takes its settings as JSON on standard input and runs until that closes.
package main

import (
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/exec"
	"strings"

	"golang.zx2c4.com/wireguard/conn"
	"golang.zx2c4.com/wireguard/device"
	"golang.zx2c4.com/wireguard/tun"
)

type settings struct {
	Interface       string `json:"interface"`
	PrivateKey      string `json:"privateKey"`
	DevicePublicKey string `json:"devicePublicKey"`
	PresharedKey    string `json:"presharedKey"`
	ListenPort      int    `json:"listenPort"`
	Address         string `json:"address"`
	DeviceAddress   string `json:"deviceAddress"`
	MTU             int    `json:"mtu"`
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func hexKey(name, encoded string) (string, error) {
	raw, err := base64.StdEncoding.DecodeString(encoded)
	if err != nil || len(raw) != 32 {
		return "", fmt.Errorf("%s is not a WireGuard key", name)
	}
	return hex.EncodeToString(raw), nil
}

func ip(arguments ...string) error {
	if output, err := exec.Command("ip", arguments...).CombinedOutput(); err != nil {
		return fmt.Errorf("ip %s: %w: %s", strings.Join(arguments, " "), err, output)
	}
	return nil
}

func run() error {
	input := json.NewDecoder(os.Stdin)
	var s settings
	if err := input.Decode(&s); err != nil {
		return fmt.Errorf("read settings from standard input: %w", err)
	}
	privateKey, err := hexKey("privateKey", s.PrivateKey)
	if err != nil {
		return err
	}
	devicePublicKey, err := hexKey("devicePublicKey", s.DevicePublicKey)
	if err != nil {
		return err
	}
	presharedKey, err := hexKey("presharedKey", s.PresharedKey)
	if err != nil {
		return err
	}

	tunnel, err := tun.CreateTUN(s.Interface, s.MTU)
	if err != nil {
		return fmt.Errorf("create the interface: %w", err)
	}
	wireguard := device.NewDevice(tunnel, conn.NewDefaultBind(), device.NewLogger(device.LogLevelError, "wireguard-peer: "))
	defer wireguard.Close()
	if err := wireguard.IpcSet(fmt.Sprintf(
		"private_key=%s\nlisten_port=%d\npublic_key=%s\npreshared_key=%s\nallowed_ip=%s/32\n",
		privateKey, s.ListenPort, devicePublicKey, presharedKey, s.DeviceAddress)); err != nil {
		return fmt.Errorf("configure the tunnel: %w", err)
	}
	if err := wireguard.Up(); err != nil {
		return fmt.Errorf("start the tunnel: %w", err)
	}
	if err := ip("address", "add", s.Address, "peer", s.DeviceAddress, "dev", s.Interface); err != nil {
		return err
	}
	if err := ip("link", "set", "dev", s.Interface, "up"); err != nil {
		return err
	}

	fmt.Println("ready")
	_, _ = io.Copy(io.Discard, io.MultiReader(input.Buffered(), os.Stdin))
	return nil
}
