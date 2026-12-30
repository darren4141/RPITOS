#!/usr/bin/env bash
# Prepares a Debian/Ubuntu laptop to run the HIL tests. Safe to run again.
#
#   sudo bash hil/setup.sh                      # list the serial ports
#   sudo bash hil/setup.sh --console /dev/serial/by-path/... \
#        [--telemetry /dev/serial/by-path/...] [--arch arm64|arm32] [--pca9685]
set -euo pipefail

CONFIG=/etc/rpitos-hil.ini
CI_USER=hil-runner

console='' telemetry='' arch=arm64 pca9685=no
while [ $# -gt 0 ]; do
  case "$1" in
    --console)   console=$2;   shift 2 ;;
    --telemetry) telemetry=$2; shift 2 ;;
    --arch)      arch=$2;      shift 2 ;;
    --pca9685)   pca9685=yes;  shift ;;
    *) echo "Unknown option: $1"; exit 1 ;;
  esac
done

if [ -z "$console" ]; then
  echo "Serial ports (named by USB socket):"
  ls -l /dev/serial/by-path/ 2>/dev/null || echo "  none found"
  echo "Pass the console one with --console. To tell them apart, plug in one at a time."
  exit 0
fi

[ "$(id -u)" -eq 0 ] || { echo "Run this with sudo"; exit 1; }
case "$arch" in arm32|arm64) ;; *) echo "--arch must be arm32 or arm64"; exit 1 ;; esac
for port in "$console" $telemetry; do
  [ -c "$port" ] || { echo "$port is not a serial port"; exit 1; }
done

apt-get update
apt-get install -y --no-install-recommends openssh-server git curl make rsync python3 python-is-python3 python3-serial \
  gcc-arm-none-eabi binutils-arm-none-eabi gcc-aarch64-linux-gnu
systemctl enable --now ssh

# The account GitHub jobs run as: serial ports only, no sudo and no password.
id "$CI_USER" >/dev/null 2>&1 || useradd --create-home --shell /bin/bash "$CI_USER"
usermod -aG dialout "$CI_USER"
if [ -n "${SUDO_USER:-}" ]; then
  usermod -aG dialout "$SUDO_USER"
fi

cat > "$CONFIG" <<EOF
[rig]
console = $console
telemetry = $telemetry
arch = $arch
pca9685 = $pca9685
EOF
chmod 644 "$CONFIG"

# Keep running with the lid closed. Takes effect after a reboot.
mkdir -p /etc/systemd/logind.conf.d
cat > /etc/systemd/logind.conf.d/rpitos-hil.conf <<EOF
[Login]
HandleLidSwitch=ignore
HandleLidSwitchExternalPower=ignore
EOF
systemctl mask sleep.target suspend.target hibernate.target hybrid-sleep.target

if dpkg -s brltty >/dev/null 2>&1; then
  echo
  echo "NOTE: brltty (Braille display support) is installed and can take over CP210x adapters."
  echo "If a port disappears and you don't use a Braille display: sudo apt-get remove brltty"
fi

echo
echo "Wrote $CONFIG:"
cat "$CONFIG"
echo
echo "Reboot, then see hil/docs.md to run a test and to connect GitHub."
