#!/usr/bin/env bash
set -euo pipefail
deb=$(realpath "$1")
stage=$(mktemp -d -t titan-package-test.XXXXXXXX)
collector_pid=
cleanup() {
    if [[ -n "$collector_pid" ]]; then kill "$collector_pid" 2>/dev/null || true; wait "$collector_pid" 2>/dev/null || true; fi
    case "$(basename "$stage")" in titan-package-test.*) rm -rf -- "$stage";; esac
}
trap cleanup EXIT
dpkg-deb --extract "$deb" "$stage/root"
for path in usr/bin/TitanDashboard usr/bin/TitanReportViewer usr/bin/TitanMonitorCLI usr/sbin/titan-monitor-service \
    usr/share/applications/titan-monitor.desktop usr/share/applications/titan-report-viewer.desktop \
    usr/lib/systemd/system/titan-monitor.service usr/share/mime/packages/titan-monitor.xml; do
    test -f "$stage/root/$path"
done
dpkg-deb --control "$deb" "$stage/control"
for script in postinst prerm postrm; do test -x "$stage/control/$script"; sh -n "$stage/control/$script"; done
"$stage/root/usr/bin/TitanMonitorCLI" --version
"$stage/root/usr/bin/TitanDashboard" --version
"$stage/root/usr/bin/TitanReportViewer" --version
"$stage/root/usr/sbin/titan-monitor-service" --socket "$stage/collector.sock" >"$stage/collector.log" 2>&1 &
collector_pid=$!
for attempt in $(seq 1 100); do [[ -S "$stage/collector.sock" ]] && break; sleep .1; done
test -S "$stage/collector.sock"
export XDG_CONFIG_HOME="$stage/config"
export SDL_RENDER_DRIVER=software
xvfb-run -a "$stage/root/usr/bin/TitanDashboard" --socket "$stage/collector.sock" --smoke-ms 2600 --check-source
"$stage/root/usr/bin/TitanMonitorCLI" --socket "$stage/collector.sock" --capture "$stage/sample.titan" --seconds 3
"$stage/root/usr/bin/TitanMonitorCLI" --archive-input "$stage/sample.titan" --stats
before=$(sha256sum "$stage/sample.titan")
xvfb-run -a "$stage/root/usr/bin/TitanReportViewer" --open "$stage/sample.titan" --smoke-ms 2100 --check-source
after=$(sha256sum "$stage/sample.titan")
test "$before" = "$after"
if "$stage/root/usr/bin/TitanReportViewer" --capture-options; then echo 'Report Viewer accepted capture controls' >&2; exit 1; fi
echo 'Full Debian payload, desktop, service, capture and read-only viewer passed'
