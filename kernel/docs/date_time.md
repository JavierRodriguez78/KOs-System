# Date and Time

The desktop's *Date and Time* launcher (`builtin:clock`) opens a window with:

- **A clock with hands**: hours, minutes and a red second hand. The hour hand
  moves on between the hours, one mark every 12 minutes. The digital time and
  the date are under it.
- **The month's calendar**: weeks start on Monday, and today is marked. `<` and
  `>` change the month, and *Today* goes back to the current one.
- **The time zone**: its name, abbreviation and offset from UTC, with
  `summer time` while it is in force, and `Automatic:` before it when it was
  detected. `<` and `>` go through *Automatic* and every zone. The line
  under it shows the RTC's time, which is UTC, and where the zone comes
  from: `the host's zone`, `public address in ES` (`, several zones` for a
  country with more than one), `nothing detected yet` or `chosen`.

The desktop's clock tile and the login screen show the same local time.
Disks made before this window still have a launcher for `/bin/date.elf`, in a
terminal: the desktop opens the window for it instead. The `date` command is
still there in the shell, and prints the RTC's time.

## Time zones

KOs keeps the RTC in UTC ([trusted_utc.hpp](../include/kernel/trusted_utc.hpp)),
as QEMU does by default. Local time is UTC plus the zone's offset, and an hour
more in summer time.

The zones are a table built into KOs
([time_zone.cpp](../src/kernel/time_zone.cpp)), not the tz database. Each
zone has one standard offset and at most one summer-time rule, as they stand
today:

| Rule | Summer time | Zones |
|---|---|---|
| EU | last Sunday of March to last Sunday of October, at 01:00 UTC | London, Dublin, Lisbon, Canary Islands, Madrid, Paris, Brussels, Amsterdam, Berlin, Zurich, Rome, Vienna, Prague, Warsaw, Budapest, Belgrade, Copenhagen, Oslo, Stockholm, Athens, Helsinki, Bucharest, Sofia, Kyiv |
| US | second Sunday of March, 02:00, to first Sunday of November, 02:00 local | Halifax, New York, Toronto, Chicago, Denver, Los Angeles, Anchorage |
| AU | first Sunday of October, 02:00, to first Sunday of April, 03:00 local | Adelaide, Sydney, Melbourne |
| NZ | last Sunday of September, 02:00, to first Sunday of April, 03:00 local | Auckland |
| none | | UTC, Lagos, Johannesburg, Istanbul, Moscow, Riyadh, Nairobi, Dubai, Karachi, Kolkata, Bangkok, Jakarta, Shanghai, Hong Kong, Taipei, Singapore, Manila, Perth, Seoul, Tokyo, Brisbane, São Paulo, Buenos Aires, Montevideo, Caracas, Bogotá, Lima, Mexico City, Phoenix, Honolulu |

Past changes of a zone's rules are not in the table: dates long before today
may show the wrong offset.

## The setting

The choice is kept in `/etc/TIME.CFG`:

```text
zone=Europe/Madrid
```

or `zone=auto`. It is read the first time a clock is drawn once the disk is
mounted, and written when the zone is changed in the window. If the file
cannot be written, the window says `(not saved)` and the zone is used until
the next boot.

## Detecting the zone

*Automatic* is the default: without the file, with `zone=auto`, or with a
zone not in the table. KOs then detects the zone at boot, in this order:

1. **The host's zone**, when QEMU hands it over as the fw_cfg file
   `opt/kos/timezone`: `-fw_cfg name=opt/kos/timezone,string=Europe/Madrid`.
   `make docker-run` passes the host's own (`/etc/timezone`, else the
   target of `/etc/localtime`), or `make docker-run TZ=Asia/Tokyo` another;
   the container hands it over as `KOS_TZ`. A name the table does not have
   is logged and ignored.
2. **The country of the public address**, which the network service already
   asks once the network is up (Team Cymru, over DNS; it is refreshed every
   10 minutes). Each country names a zone of the table; one without a zone
   of its own takes the nearest one with its offset and rules (Luxembourg,
   Brussels). A country with several zones takes its most populous one, and
   the window says so: the United States New York, Spain Madrid (not the
   Canary Islands), Australia Sydney, Brazil São Paulo, Russia Moscow. A VPN
   gives the VPN's country.
3. Otherwise UTC, until something is detected.

The serial log says what was used: `Time zone: the host's: Europe/Madrid`,
`Time zone: Europe/Madrid (the public address is in ES, which has several
zones)` or `Time zone: chosen in /etc/TIME.CFG: America/New_York`.

## Tests

- **Host** (`cmake --build build --target time_tests`): every day from 1900 to
  2200 and its day of the week, leap years, the summer-time changes of each
  rule to the second, the table's names, and the countries' zones.
- The table was also compared, during development, with the tz database
  (Python's `zoneinfo`): every zone, every 30 minutes of 2025 to 2027, with
  the same offset and abbreviation. British Columbia's permanent summer time
  (from November 2026) is why Vancouver is not in the table.
- **QEMU** (`ring3-time-zone-test`, `tools/time_zone_detect_test.py`): the
  host's zone; a chosen zone over the host's; a host zone not in the table.
  With `--internet`, the public address's country.
- **QEMU** (by hand): the window opened from the desktop; the zone changed to
  Europe/Madrid and written to the file; the month changed; and a boot with
  `zone=America/New_York` already in the file.
