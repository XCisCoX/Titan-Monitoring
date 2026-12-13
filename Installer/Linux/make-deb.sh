#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 3 ]]; then
    echo "usage: $0 <TitanMonitorCLI> <version> <output.deb>" >&2
    exit 2
fi

binary=$1
version=$2
output=$3
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

install -Dm755 "$binary" "$stage/usr/bin/TitanMonitorCLI"
install -Dm644 "$repo_root/README.md" "$stage/usr/share/doc/titan-monitor/README.md"
mkdir -p "$stage/DEBIAN"

cat > "$stage/DEBIAN/control" <<EOF
Package: titan-monitor
Version: $version
Section: utils
Priority: optional
Architecture: amd64
Maintainer: Titan Monitor <noreply@example.com>
Depends: libsqlite3-0
Description: Titan Monitor archive and replay CLI
 Titan Monitor is a Windows observability console. This Debian package
 contains the portable Linux archive/replay CLI. The dashboard, ETW
 collector, WFP capture, service, and kernel driver are Windows-only.
EOF

mkdir -p "$(dirname "$output")"
dpkg-deb --build --root-owner-group "$stage" "$output"
