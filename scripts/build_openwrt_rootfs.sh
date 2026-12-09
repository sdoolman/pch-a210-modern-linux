#!/usr/bin/env bash
set -euo pipefail

OPENWRT_VER="${OPENWRT_VER:-24.10.1}"
TARBALL="openwrt-${OPENWRT_VER}-malta-le-default-rootfs.tar.gz"
URL="https://downloads.openwrt.org/releases/${OPENWRT_VER}/targets/malta/le/${TARBALL}"

WORK_DIR="${WORK_DIR:-/home/stavd/src/openwrt_a210}"
CACHE_DIR="${WORK_DIR}/cache"
ROOTFS="${WORK_DIR}/rootfs"
OUT_SQFS="${WORK_DIR}/openwrt-a210.sqfs"

mkdir -p "${CACHE_DIR}"

if [ ! -f "${CACHE_DIR}/${TARBALL}" ]; then
    echo "[*] Downloading ${URL}..."
    curl --connect-timeout 15 --max-time 180 --retry 3 -fSL -o "${CACHE_DIR}/${TARBALL}.tmp" "${URL}"
    mv "${CACHE_DIR}/${TARBALL}.tmp" "${CACHE_DIR}/${TARBALL}"
fi

echo "[*] Extracting ${TARBALL}..."
rm -rf "${ROOTFS}"
mkdir -p "${ROOTFS}"
tar -xzf "${CACHE_DIR}/${TARBALL}" -C "${ROOTFS}"

# 1. Remove Malta 6.6.x kernel modules (we run Linux 4.9 built-in kernel)
rm -rf "${ROOTFS}/lib/modules"
mkdir -p "${ROOTFS}/lib/modules"

# 2. Strip incompatible kmods feed from opkg distfeeds
if [ -f "${ROOTFS}/etc/opkg/distfeeds.conf" ]; then
    sed -i '/openwrt_kmods/d' "${ROOTFS}/etc/opkg/distfeeds.conf"
fi

# 3. Configure OpenWrt as a standard LAN Client ("Dumb AP") via UCI
# Keeps dnsmasq, odhcpd, and firewall binaries intact and configurable via LuCI,
# while preventing DHCP conflicts on the user's LAN out of the box.
rm -f "${ROOTFS}/etc/board.d/99-default_network" \
      "${ROOTFS}/etc/uci-defaults/11_network-migrate-bridges" \
      "${ROOTFS}/etc/uci-defaults/15_odhcpd" 2>/dev/null || true

mkdir -p "${ROOTFS}/etc/config"
cat << 'EOF' > "${ROOTFS}/etc/config/dhcp"
config dnsmasq
	option domainneeded '1'
	option localise_queries '1'
	option rebind_protection '1'
	option local '/lan/'
	option domain 'lan'
	option expandhosts '1'
	option authoritative '0'
	option readethers '1'
	option leasefile '/tmp/dhcp.leases'
	option resolvfile '/tmp/resolv.conf.d/resolv.conf.auto'
	option port '0'

config dhcp 'lan'
	option interface 'lan'
	option ignore '1'
	option ra 'disabled'
	option dhcpv6 'disabled'
EOF

cat << 'EOF' > "${ROOTFS}/etc/config/firewall"
config defaults
	option input 'ACCEPT'
	option output 'ACCEPT'
	option forward 'ACCEPT'

config zone
	option name 'lan'
	list network 'lan'
	option input 'ACCEPT'
	option output 'ACCEPT'
	option forward 'ACCEPT'
EOF

# 4. Configure static LAN networking (eth0 = 192.168.1.4/24, gw 192.168.1.1)
mkdir -p "${ROOTFS}/etc/config"
cat << 'EOF' > "${ROOTFS}/etc/config/network"
config interface 'loopback'
	option device 'lo'
	option proto 'static'
	option ipaddr '127.0.0.1'
	option netmask '255.0.0.0'

config interface 'lan'
	option device 'eth0'
	option proto 'static'
	option ipaddr '192.168.1.4'
	option netmask '255.255.255.0'
	option gateway '192.168.1.1'
	list dns '1.1.1.1'
	list dns '8.8.8.8'
EOF

cat << 'EOF' > "${ROOTFS}/etc/config/system"
config system
	option hostname 'pch-a210'
	option timezone 'UTC'
	option ttylogin '0'
	option log_size '64'

config timeserver 'ntp'
	option enabled '1'
	option enable_server '0'
	list server '0.openwrt.pool.ntp.org'
	list server '1.openwrt.pool.ntp.org'
	list server '2.openwrt.pool.ntp.org'
	list server '3.openwrt.pool.ntp.org'
EOF

cat << 'EOF' > "${ROOTFS}/etc/config/dropbear"
config dropbear
	option PasswordAuth 'on'
	option RootPasswordAuth 'on'
	option Port '22'
EOF

# 5. Early Hardware Watchdog Pet Daemon (START=05)
# Note: OpenWrt procd also opens /dev/watchdog automatically when tangox_wdt is present;
# this fallback ensures /dev/watchdog is kept alive even before procd/ubus settles.
cat << 'EOF' > "${ROOTFS}/etc/init.d/pch-watchdog"
#!/bin/sh /etc/rc.common

START=05
STOP=99
USE_PROCD=1

start_service() {
    procd_open_instance
    procd_set_param command /bin/sh -c 'if [ -c /dev/watchdog ]; then
        exec 3>/dev/watchdog 2>/dev/null || exit 0
        while true; do
            printf "1" >&3 2>/dev/null || exit 0
            sleep 10
        done
    fi'
    procd_close_instance
}
EOF
chmod +x "${ROOTFS}/etc/init.d/pch-watchdog"
ln -sf ../init.d/pch-watchdog "${ROOTFS}/etc/rc.d/S05pch-watchdog"

# 6. Web Remote Control CGI on :8080/cgi-bin/ctl (START=20) via native uhttpd
mkdir -p "${ROOTFS}/www/cgi-bin"
cat << 'EOF' > "${ROOTFS}/www/cgi-bin/ctl"
#!/bin/sh
printf "Status: 200 OK\r\n"
printf "Content-Type: application/json\r\n"
printf "Access-Control-Allow-Origin: *\r\n"
printf "Access-Control-Allow-Methods: GET, OPTIONS\r\n"
printf "Access-Control-Allow-Private-Network: true\r\n\r\n"
[ "$REQUEST_METHOD" = "OPTIONS" ] && exit 0
case "$QUERY_STRING" in
    *action=reboot*)
        printf '{"status":"ok","action":"rebooting_stock"}\n'
        (sleep 1; sync; /sbin/reboot -f) >/dev/null 2>&1 &
        ;;
    *)
        KVER=$(uname -r 2>/dev/null || echo "4.9.0")
        REL=$(grep '^VERSION_ID=' /etc/os-release 2>/dev/null | cut -d'"' -f2 || echo "24.10.1")
        printf '{"status":"ok","os":"openwrt","release":"%s","kernel":"%s"}\n' "$REL" "$KVER"
        ;;
esac
EOF
chmod +x "${ROOTFS}/www/cgi-bin/ctl"

cat << 'EOF' > "${ROOTFS}/etc/init.d/pch-ctl"
#!/bin/sh /etc/rc.common

START=20
STOP=90
USE_PROCD=1

start_service() {
    procd_open_instance
    procd_set_param command /usr/sbin/uhttpd -f -p 0.0.0.0:8080 -h /www -c /cgi-bin
    procd_set_param respawn
    procd_close_instance
}
EOF
chmod +x "${ROOTFS}/etc/init.d/pch-ctl"
ln -sf ../init.d/pch-ctl "${ROOTFS}/etc/rc.d/S20pch-ctl"

# 7. Ensure /etc/inittab spawns console shell cleanly in QEMU & serial
cat << 'EOF' > "${ROOTFS}/etc/inittab"
::sysinit:/etc/init.d/rcS S boot
::shutdown:/etc/init.d/rcS K shutdown
ttyS0::askfirst:/usr/libexec/login.sh
EOF

# 8. Build compressed SquashFS (XZ for minimal RAM/transfer footprint)
rm -f "${OUT_SQFS}"
mksquashfs "${ROOTFS}" "${OUT_SQFS}" -comp xz -b 262144 -no-xattrs -all-root -quiet
ls -lh "${OUT_SQFS}"
echo "[+] OpenWrt ${OPENWRT_VER} SquashFS ready: ${OUT_SQFS}"
