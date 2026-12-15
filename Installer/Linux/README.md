# Titan Monitor for Debian and Ubuntu

The `.deb` installs the graphical **Titan Monitor** desktop, **Titan Report Viewer**,
the **TitanMonitorCLI**, desktop launchers, the `.titan` MIME handler and the
automatically enabled **titan-monitor.service** collector.

```bash
sudo apt install ./titan-monitor_*_amd64.deb
TitanDashboard
systemctl status titan-monitor.service
```

The desktop runs as your normal user. The service reads existing Linux interfaces;
no custom kernel module, DKMS package, Secure Boot change or kernel rebuild is needed.
Packages built on Debian 12 support Debian 12+ and compatible Ubuntu releases with
SDL 2.26+ (including Ubuntu 24.04). Runtime dependency versions are computed from the
actual binaries with `dpkg-shlibdeps`.

## Available sources

| Source | Data |
| --- | --- |
| `/proc/stat`, `/proc/meminfo` | CPU capacity and physical memory |
| `/proc/<pid>/stat`, `io`, `task` | Process identities, names, RSS, CPU and permitted I/O; thread snapshots |
| `/proc/diskstats`, `/sys/class/block` | Whole-device disk rates, excluding partitions, loop devices and device-mapper duplicates |
| `/proc/net/dev` | Interface receive/send rates, including loopback |
| `/proc/net/tcp*`, `udp*`, process FDs | Socket protocol, local/remote endpoint, state and observable owning PID |
| `/proc/modules` | Loaded module name, state, size, dependencies and reference count |
| `AF_PACKET` | Opt-in full packet observations; capture/drop/truncation evidence |

The resource collector polls once per second. It can miss processes or threads that
start and finish between samples. These sources do not provide a complete syscall,
file-operation, IRQ, scheduler or module-execution trace. Thread CPU rates, cycle
counts and per-process network throughput remain unavailable when not supplied by
the source. Socket queues are never presented as throughput. Raw packet observations
are not attributed to a PID without supporting evidence. Interface offload and the
network stack can affect packet representation; encrypted payloads stay encrypted.

## Access and service scope

Unprivileged service clients receive their own process details and system resource
totals. Root and members of the `titan-monitor` group receive whole-system details and
may explicitly request packet bytes. Installing with `sudo apt install` adds the
invoking `SUDO_USER` account to that group. The collector checks the account database
on connection, so a new desktop connection works without logging out. A graphical
installer may not provide `SUDO_USER`; an administrator can grant access explicitly:

```bash
sudo adduser "$USER" titan-monitor
```

Group membership permits observation of other users' process metadata and network
traffic; administrators should grant it deliberately. The daemon authenticates Unix
socket peers with `SO_PEERCRED`, bounds connections and queues, reports overflow, and
exposes no process-control or arbitrary-file-write command. Its systemd unit limits
capabilities and write access. Packet capture uses `CAP_NET_RAW` only when selected.
The GUI falls back to local procfs sampling if the service is unavailable, with the
reduced source and permissions shown in Diagnostics. Raw packets require the service.

## Recording and Report Viewer

**Start capture** selects CPU, memory, process I/O, threads, connections, modules and
optional packet bytes. **Stop capture and save** finalizes a compressed `.titan` file.
The default is the user's Documents known directory under `TitanMonitorRecords`;
Settings provides a folder picker. Files are created with the desktop user's rights.
The privileged daemon never receives or opens a user-provided destination path.
Incomplete captures retain `.titan.partial` files and never overwrite another report.

```bash
TitanMonitorCLI --capture capture.titan --seconds 10
TitanMonitorCLI --archive-input capture.titan --stats
TitanReportViewer --open capture.titan
```

The viewer uses the desktop layout and shared Titan theme/report model. It opens
archives read-only, supports historical time selection and event paging, and displays
missing measurements as unavailable. Windows `.titan` dashboard measurements can also
be read; platform-specific ETW records remain accessible in the event table. Linux raw
packet records include their original bytes, with byte paging in Event details.

## Build and package

```bash
sudo apt install build-essential cmake ninja-build pkg-config libsdl2-dev \
  libsdl2-image-dev libsqlite3-dev dpkg-dev fonts-dejavu-core xvfb xauth
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-linux --parallel 2
ctest --test-dir build-linux --output-on-failure
bash Installer/Linux/make-deb.sh build-linux/bin 0.2.0 build-linux/titan-monitor_0.2.0_amd64.deb
```

Packaging fails if any of the desktop, viewer, service or CLI is missing. Removing
the package stops the service and removes its programs and launchers. User recordings
and preferences remain intact.
