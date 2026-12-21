# Date and Time

The desktop's *Date and Time* launcher (`builtin:clock`) opens a window with:

- **A clock with hands**: hours, minutes and a red second hand. The hour hand
  moves on between the hours, one mark every 12 minutes. The digital time and
  the date are under it.
- **The month's calendar**: weeks start on Monday, and today is marked. `<` and
  `>` change the month, and *Today* goes back to the current one.
- **The time zone**: its name, abbreviation and offset from UTC, with
  `summer time` while it is in force. `<` and `>` choose another zone. The
  line under it shows the RTC's time, which is UTC.

The desktop's clock tile and the login screen show the same local time.
Disks made before this window still have a launcher for `/bin/date.elf`, in a
terminal: the desktop opens the window for it instead. The `date` command is
still there in the shell, and prints the RTC's time.

## Time zones

KOs keeps the RTC in UTC ([trusted_utc.hpp](../include/kernel/trusted_utc.hpp)),
as QEMU does by default. Local time is UTC plus the zone's offset, and an hour
more in summer time.

The zones are a small table built into KOs
([time_zone.cpp](../src/kernel/time_zone.cpp)), not the tz database. Each
zone has one standard offset and at most one summer-time rule, as they stand
today:

| Rule | Summer time | Zones |
|---|---|---|
| EU | last Sunday of March to last Sunday of October, at 01:00 UTC | London, Lisbon, Canary Islands, Madrid, Paris, Berlin, Rome, Athens |
| US | second Sunday of March, 02:00, to first Sunday of November, 02:00 local | New York, Chicago, Denver, Los Angeles |
| AU | first Sunday of October, 02:00, to first Sunday of April, 03:00 local | Sydney |
| NZ | last Sunday of September, 02:00, to first Sunday of April, 03:00 local | Auckland |
| none | | UTC, Moscow, Dubai, Kolkata, Shanghai, Tokyo, São Paulo, Buenos Aires, Bogotá, Lima, Mexico City, Honolulu |

Past changes of a zone's rules are not in the table: dates long before today
may show the wrong offset.

## The setting

The chosen zone is kept in `/etc/TIME.CFG`:

```text
zone=Europe/Madrid
```

It is read the first time a clock is drawn once the disk is mounted, and
written when the zone is changed in the window. Without the file, or with a
zone not in the table, the clocks show UTC. If the file cannot be written,
the window says `(not saved)` and the zone is used until the next boot.

## Tests

- **Host** (`cmake --build build --target time_tests`): every day from 1900 to
  2200 and its day of the week, leap years, the summer-time changes of each
  rule to the second, and the table's names.
- The table was also compared, during development, with the tz database
  (Python's `zoneinfo`): every zone, every 30 minutes of 2025 to 2027, with
  the same offset and abbreviation (1,366,560 times).
- **QEMU** (by hand): the window opened from the desktop; the zone changed to
  Europe/Madrid and written to the file; the month changed; and a boot with
  `zone=America/New_York` already in the file.
