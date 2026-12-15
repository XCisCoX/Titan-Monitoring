#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 3 ]]; then
    echo "usage: $0 <directory-containing-all-Titan-binaries> <version> <output.deb>" >&2
    exit 2
fi

binary_dir=$1
[[ -f "$binary_dir" ]] && binary_dir=$(dirname "$binary_dir")
version=$2
output=$3
dpkg --validate-version "$version"
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
binary_dir=$(cd "$binary_dir" && pwd)
for executable in TitanMonitorCLI TitanDashboard TitanReportViewer TitanService; do
    if [[ ! -x "$binary_dir/$executable" ]]; then
        echo "Missing $executable. The Debian package requires the desktop, viewer, service and CLI." >&2
        exit 1
    fi
done
stage=$(mktemp -d -t titan-deb.XXXXXXXX)
scan=$(mktemp -d -t titan-deps.XXXXXXXX)
cleanup() {
    for path in "$stage" "$scan"; do
        case "$(basename "$path")" in titan-deb.*|titan-deps.*) rm -rf -- "$path";; *) echo 'Unexpected packaging directory' >&2;; esac
    done
}
trap cleanup EXIT

for executable in TitanMonitorCLI TitanDashboard TitanReportViewer; do install -Dm755 "$binary_dir/$executable" "$stage/usr/bin/$executable"; done
install -Dm755 "$binary_dir/TitanService" "$stage/usr/sbin/titan-monitor-service"
install -Dm644 "$repo_root/Installer/Linux/titan-monitor.service" "$stage/usr/lib/systemd/system/titan-monitor.service"
for desktop in titan-monitor titan-report-viewer; do
    install -Dm644 "$repo_root/Installer/Linux/$desktop.desktop" "$stage/usr/share/applications/$desktop.desktop"
done
install -Dm644 "$repo_root/Installer/Linux/titan-monitor.xml" "$stage/usr/share/mime/packages/titan-monitor.xml"
install -Dm644 "$repo_root/Dashboard/assets/titan-logo.png" "$stage/usr/share/pixmaps/titan-monitor.png"
install -Dm644 "$repo_root/README.md" "$stage/usr/share/doc/titan-monitor/README.md"
install -Dm644 "$repo_root/Installer/Linux/README.md" "$stage/usr/share/doc/titan-monitor/Linux.md"
install -Dm644 "$repo_root/LICENSE" "$stage/usr/share/doc/titan-monitor/copyright"
mkdir -p "$stage/DEBIAN" "$scan/debian"
cat > "$scan/debian/control" <<EOF
Source: titan-monitor
Section: admin
Priority: optional
Maintainer: Titan Monitor <noreply@example.com>

Package: titan-monitor
Architecture: any
Description: Titan Monitor desktop and collector
EOF
dependencies=$(cd "$scan" && dpkg-shlibdeps -O \
    -e "$stage/usr/bin/TitanDashboard" -e "$stage/usr/bin/TitanReportViewer" \
    -e "$stage/usr/bin/TitanMonitorCLI" -e "$stage/usr/sbin/titan-monitor-service")
dependencies=${dependencies#shlibs:Depends=}

cat > "$stage/DEBIAN/control" <<EOF
Package: titan-monitor
Version: $version
Section: admin
Priority: optional
Architecture: $(dpkg --print-architecture)
Installed-Size: $(du -sk "$stage/usr" | cut -f1)
Maintainer: Titan Monitor <noreply@example.com>
Depends: $dependencies, libsqlite3-0, fonts-dejavu-core, desktop-file-utils, shared-mime-info, init-system-helpers (>= 1.54~), adduser, systemd
Description: Titan Monitor desktop, report viewer and Linux collector service
 Native graphical monitoring of CPU, memory, processes, disks, connections,
 kernel modules and optional full packet bytes. Includes .titan recording,
 Report Viewer, the archive CLI and an automatically enabled systemd service.
 Collection uses existing Linux kernel interfaces; no DKMS driver is required.
EOF
for script in postinst prerm postrm; do install -m755 "$repo_root/Installer/Linux/$script" "$stage/DEBIAN/$script"; done

mkdir -p "$(dirname "$output")"
dpkg-deb --build --root-owner-group "$stage" "$output"
