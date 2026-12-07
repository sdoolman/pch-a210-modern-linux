#!/usr/bin/env python3
"""
Popcorn Hour A-210 Power & Standby Controller (scripts/power_control.py)

Easy LAN power management for conserving power on the Popcorn Hour A-210:
  - status   : Detect whether the board is on Stock OS, Modern Linux 4.9, or Off/Deep Standby.
  - standby  : Enter Network Standby (LED White -> Amber/Red, HDMI off, HDD spin-down; wakeable via LAN).
               If currently running Linux 4.9, cleanly warm-reboots to Stock OS first, then enters standby.
  - on       : Wake from Network Standby back to active mode (LED -> White).
  - off      : Enter Deep Power-Off (Solid Red LED, ~1W; Ethernet off — requires IR remote or front button to wake).

Usage:
  python scripts/power_control.py status  [--ip 192.168.1.4]
  python scripts/power_control.py standby [--ip 192.168.1.4]
  python scripts/power_control.py on      [--ip 192.168.1.4]
  python scripts/power_control.py off     [--ip 192.168.1.4]
"""

import argparse
import socket
import sys
import time
import urllib.parse
import urllib.request


def port_open(ip: str, port: int, timeout: float = 1.5) -> bool:
    try:
        with socket.create_connection((ip, port), timeout=timeout):
            return True
    except OSError:
        return False


def detect_state(ip: str) -> str:
    if port_open(ip, 8008):
        return "stock"
    if port_open(ip, 22) or port_open(ip, 2323):
        return "linux49"
    if port_open(ip, 23):
        return "telnet_only"
    return "off"


def send_davidbox_key(ip: str, key: str, timeout: float = 4.0) -> str:
    url = f"http://{ip}:8008/system?arg0=send_key&arg1={urllib.parse.quote(key)}"
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        return resp.read().decode("utf-8", errors="ignore")


def reboot_linux49_to_stock(ip: str, wait_secs: int = 60) -> bool:
    print(f"[*] Board at {ip} is running Modern Linux 4.9 — triggering clean warm reboot to Stock OS...")
    port = 2323 if port_open(ip, 2323) else 23
    try:
        with socket.create_connection((ip, port), timeout=5) as s:
            s.settimeout(2.0)
            try:
                s.recv(4096)
            except OSError:
                pass
            s.sendall(b"sync; /bin/busybox reboot -f\n")
            time.sleep(1.0)
    except OSError as exc:
        print(f"[!] Could not send reboot over port {port}: {exc}")
        return False

    print(f"[*] Waiting up to {wait_secs}s for Stock OS (:8008) to come back...")
    deadline = time.time() + wait_secs
    time.sleep(8)
    while time.time() < deadline:
        if port_open(ip, 8008, timeout=1.5):
            print("[+] Stock OS (:8008) is online.")
            time.sleep(2)
            return True
        time.sleep(2)

    print("[!] Timed out waiting for Stock OS (:8008).")
    return False


def main() -> int:
    parser = argparse.ArgumentParser(description="Popcorn Hour A-210 Power & Standby Controller")
    parser.add_argument("action", choices=["status", "standby", "on", "off"],
                        help="Power action to perform")
    parser.add_argument("--ip", default="192.168.1.4",
                        help="IP address of Popcorn Hour A-210 (default: 192.168.1.4)")
    args = parser.parse_args()

    state = detect_state(args.ip)

    if args.action == "status":
        labels = {
            "stock": "ONLINE (Stock Syabas OS — port 8008 active)",
            "linux49": "ONLINE (Modern Linux 4.9 — SSH/Telnet active)",
            "telnet_only": "ONLINE (Telnet :23 only — :8008 unavailable)",
            "off": "OFF / Deep Standby (unreachable over LAN)",
        }
        print(f"[*] {args.ip}: {labels[state]}")
        return 0

    if args.action == "on":
        if state == "linux49":
            print(f"[+] {args.ip} is already awake (running Modern Linux 4.9).")
            return 0
        if state == "off":
            print(f"[!] {args.ip} is unreachable (Deep Standby / Power Off cuts Ethernet).")
            print("    Wake it using the IR remote POWER button or front power button.")
            return 1
        resp = send_davidbox_key(args.ip, "power_on")
        ok = "<returnValue>0</returnValue>" in resp
        print(f"[{'+'if ok else '!'}] Sent power_on to {args.ip}:8008 ({'OK' if ok else resp.strip()})")
        return 0 if ok else 1

    # standby or off
    if state == "off":
        print(f"[+] {args.ip} is already off / in Deep Standby.")
        return 0

    if state == "linux49":
        if not reboot_linux49_to_stock(args.ip):
            return 1
        state = "stock"

    if state != "stock":
        print(f"[!] Port 8008 is not reachable on {args.ip} (state={state}); cannot send DavidBox standby key.")
        return 1

    if args.action == "standby":
        # 'suspend' puts the A-210 into low-power Network Standby (HDMI off, HDD sleep, :8008 stays awake)
        resp = send_davidbox_key(args.ip, "suspend")
        ok = "<returnValue>0</returnValue>" in resp
        print(f"[{'+'if ok else '!'}] Sent standby (suspend) to {args.ip}:8008 ({'OK' if ok else resp.strip()})")
        if ok:
            print("    LED should switch White -> Amber/Red. Wake anytime with: python scripts/power_control.py on")
        return 0 if ok else 1

    if args.action == "off":
        # 'power_off' puts the A-210 into Deep Standby (Solid Red LED, ~1W, Ethernet off)
        try:
            resp = send_davidbox_key(args.ip, "power_off")
            ok = "<returnValue>0</returnValue>" in resp
            print(f"[{'+'if ok else '!'}] Sent deep power_off to {args.ip}:8008 ({'OK' if ok else resp.strip()})")
        except OSError:
            print(f"[+] Deep power_off sent to {args.ip}:8008 (connection closed as SoC powered down).")
            ok = True
        if ok:
            print("    Solid Red LED (~1W). Wake with IR remote POWER button or physical power button.")
        return 0 if ok else 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
