# InfluxDB Data Collector for Axis Devices

[![Release](https://img.shields.io/github/v/release/Mo3he/acap_influxdb_data_collector?style=flat)](https://github.com/Mo3he/acap_influxdb_data_collector/releases)
[![License](https://img.shields.io/github/license/Mo3he/acap_influxdb_data_collector?style=flat)](LICENSE)
[![Build](https://github.com/Mo3he/acap_influxdb_data_collector/actions/workflows/build.yml/badge.svg)](https://github.com/Mo3he/acap_influxdb_data_collector/actions/workflows/build.yml)
[![Super-Linter](https://github.com/Mo3he/acap_influxdb_data_collector/actions/workflows/super-linter.yml/badge.svg)](https://github.com/Mo3he/acap_influxdb_data_collector/actions/workflows/super-linter.yml)
[![Sponsor](https://img.shields.io/badge/Sponsor%20My%20Work-EA4AAA?style=flat&logo=github&logoColor=white)](https://github.com/sponsors/Mo3he)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://www.buymeacoffee.com/mo3he)

An AXIS Camera Application Platform (ACAP) that collects sensor readings and
device data from Axis devices and sends them to InfluxDB v2 for long-term
history, queries and dashboards.

**[Visit the Homepage](https://axis.mohome.net/acap_influxdb_data_collector/)**

> **Disclaimer:** Independent, community-developed ACAP package. Not an official
> Axis product and not affiliated with, endorsed by, or supported by Axis
> Communications AB or InfluxData, Inc. Use at your own risk.

## Overview

The collector reads sensor data through VAPIX and device APIs, and system
metrics from the local device. It writes the selected readings to InfluxDB v2
using the line protocol. Collect air-quality, people-count and thermal data
on supported devices, with optional system metrics alongside them:

| Type | Description |
|---|---|
| Air Quality | CO2, temperature, humidity, VOC, NOx, AQI, PM1.0/2.5/4.0/10.0 (AXIS D6310) |
| People Counter | Occupancy, total in, total out (P8815-2 3D people counter) |
| Thermometry | Per-zone average, minimum and maximum temperatures and trigger state (thermal cameras) |
| Spot Temperature | Single spot temperature reading (thermal cameras) |
| CPU Usage | Share of CPU time in use since the last poll, all cores (%), and the 15-minute load average |
| Memory Usage | RAM usage % |
| Network | Data sent on eth0 (kbit/s) |
| CPU Temperature | SoC temperature, or the device's first temperature sensor when the SoC reading is unavailable |
| Uptime | Device uptime in seconds |
| SD Card Usage | Storage usage % |

Available readings depend on the device model, sensors and supported APIs.

## Compatibility

- **AXIS OS:** 11.11 through 13.
- Tested on AXIS OS 11.11, 12.11 and 13. Thermal and people-counter readings
  are not device-tested.
- **Architectures:** `aarch64` and `armv7hf`.
- **Requires:** an InfluxDB v2 instance.

## Installation

> **Signed packages:** Release `.eap` files are signed with the Axis ACAP
> signing service and install normally on AXIS OS 12.10 and later.
>
> **Upgrading from an earlier version?** The signing vendor changed, so
> installing over a previously installed unsigned build can fail with
> **"Couldn't install: app"** (device log: *"Vendor ID in manifest does not
> match the vendor ID of the previous version"*). To upgrade: back up your app
> configuration, **uninstall** the old version, then install the signed one.

Get the latest version from
[Releases](https://github.com/Mo3he/acap_influxdb_data_collector/releases) and
install the appropriate `.eap` file via the device web interface at:

```text
http://<device-ip>/#settings/apps
```

The settings page tells when there is a newer version. For that, the browser that
shows the page (not the camera) asks GitHub for the newest release, at most once a day
and when you press *Check for updates*. GitHub then sees your browser's IP address
and the camera's address as you typed it (`Origin`, for example `http://192.168.1.50`).

## Configuration

Open the ACAP settings page, enter your InfluxDB connection details (URL,
organization, bucket, API token), select the data types you want to collect, set
the poll interval, and enable collection.

**Test Connection** checks the values on the page, saved or not: it sends an
empty write, which InfluxDB accepts only when the URL, organization, bucket
and token are all right. A token with write access to the bucket is enough.

Each poll sends all its readings in one write. The page shows the last write
or the reason writes fail (for example `HTTP 401: unauthorized access`), and
a failure is logged once, not on every poll. While writes fail, the app's
**InfluxDB Write Error** event is active, so a device event rule can notify
you; it clears when writes succeed again.

<img width="670" height="893" alt="Settings screenshot" src="https://github.com/user-attachments/assets/43376481-3c61-43e2-9491-906c4141e08f" />

## Ports & security

The collector opens no inbound ports. It makes outbound connections only: to your
InfluxDB v2 instance (the URL you configure) and VAPIX calls to the local device.
The InfluxDB API token and other connection details are stored in plain text in
the app's settings file on the camera (`localdata/settings.json`). Only camera
administrators can change them, through the admin-only settings endpoint. The
token is never sent back: the page shows whether one is saved, a blank field keeps
it, and a new URL needs it again. Use an InfluxDB token restricted to the target bucket.

## How it works

- **C backend:** collects sensor data via VAPIX and device APIs, reads local
  system metrics, and writes to InfluxDB using the v2 line protocol.
- **FastCGI HTTP endpoints** (admin only): `app` (GET, returns the
  whole app object including the `settings`),
  `settings` (GET/POST), `test`
  (GET checks the saved settings, POST checks `{url, org, bucket, token}`),
  `status` (write state, last write, last error, points written), `debug`.
- **GLib main loop:** periodic collection via `g_timeout_add_seconds`.

## Build from source

Requires Docker or Podman.

```sh
./build.sh
```

This produces two `.eap` packages: `aarch64` for newer devices and `armv7hf`
for older ones.

## Links

- [InfluxDB](https://www.influxdata.com/)
- [Axis Communications](https://www.axis.com/)

## License

The packaging and app code in this repository is licensed under BSD 3-Clause (see
[LICENSE](LICENSE)). Bundled upstream components (`ACAP.c` and cJSON, both MIT) are
listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
