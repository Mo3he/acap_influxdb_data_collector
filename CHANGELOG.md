# Changelog

All notable changes to this project are documented here. Each version
links to its full release notes on GitHub.

The format is based on [Keep a Changelog](https://keepachangelog.com/).

## 1.1.4 - 2026-12-22

- Release 1.1.4.
- **Security:** another website could make the camera try a connection to a
  server through the browser of somebody who was logged in to the camera. The
  connection test now accepts only JSON, as saving settings already did.
  The camera's own API can still be misused this way, which Axis
  [can't change](https://www.axis.com/files/faq/Advisory_Cross-Site_Request_Forgery.pdf):
  don't open other websites while logged in as an administrator.
- New look for the app's page, like Event Engine and the camera's own pages: light
  and dark, a layout for phones, and the state of the writing always at the top.
  All settings and functions are the same.
- The page tells when there is a newer version, with a link to it, and has a
  *Check for updates* button. The browser asks GitHub at most once a day.
- **Security:** the saved API token is no longer sent back to the page or to anyone
  who reads `settings` or `app`. The page shows whether one is saved; a blank field
  keeps it, and a new URL needs the token again.
- Asked to stop while it was still starting, as right after an update, the app
  could miss that and stop only after up to 90 seconds. It now stops at once.
- After an update, the browser fetches the page's new style and script files by itself.
  Before, it could go on using the old ones, and the page looked wrong until a forced refresh.

## 1.1.3 - 2026-12-06

- Release 1.1.3.
- `cpu_usage_pct` is now the CPU time in use since the last poll (0-100 %).
  It was the 15-minute load average times 100, which can pass 100 on a busy
  device; that value is now sent as `load_average_15m`.
- Fix a crash risk: saving settings while a poll was running could free the
  settings the poll was using.
- Temperature on devices whose thermal zone the app cannot read (AXIS OS 13)
  comes from the device's first temperature sensor.
- Organization and bucket names with spaces or other special characters
  work (they were not URL-encoded).
- A server URL ending in `/` works (writes went to the InfluxDB web UI).
- Test Connection checks the organization, bucket and token, not only that
  the server answers, and tests the values on the page before saving.
- The settings page shows the last write or why writes fail. The InfluxDB
  Write Error event, declared but never fired, is now a state that is on
  while writes fail.
- One write per poll instead of one per reading, with a 5 s connect timeout.
- The log is quiet: no line per write or per poll while disabled, and a
  failing server is logged once (and again when it recovers).
- Installs on AXIS OS 11.11 and later (was 12.10).
- Update the bundled cJSON to 1.7.19 (hardening fixes from upstream).

## [1.1.2-Signed] - 2026-07-21 - InfluxDB Data Collector 1.1.2 (Signed)

- Packages are now signed with the Axis ACAP signing service and install
  normally on AXIS OS 12.10 and later.
- Vendor updated to `moshe@mohome.net` with the registered vendor ID.
- Upgrading from an earlier unsigned version can fail with "Couldn't
  install: app" (device log: "Vendor ID in manifest does not match the
  vendor ID of the previous version"). Back up your config, uninstall the
  old version, then install this one.

## [1.1.2] - 2026-07-07

## [1.1.1] - 2026-03-24

[1.1.2]: https://github.com/Mo3he/acap_influxdb_data_collector/releases/tag/v1.1.2
[1.1.1]: https://github.com/Mo3he/acap_influxdb_data_collector/releases/tag/v1.1.1
