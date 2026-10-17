# ESP32-C3 Releases

How this port is versioned, and what is in each release.

## The scheme

One branch per release, named `release/<major>.<minor>`, with a matching
annotated tag `v9.9.9-r<major>.<minor>`.

The tag is not decoration: `tools/gitinfo.py` runs `git describe` and bakes
the result into `git_version.auto.h`, so the firmware reports its own version.
Untagged builds call themselves `v9.9.9-dev`.

### Why the version numbers stay at 9.9.9

`gitinfo.py` parses the tag as `v<major>[.<minor>][.<patch>][-suffix]`, and
those numbers are what the watch tells the world: the DIS firmware-revision
characteristic, the version response to the phone, and
`watch_info_get_firmware_version()` for third-party apps.

Real Pebble firmware is 2.x to 4.x. A watch reporting 1.0 looks *older* than
any of it, which invites a companion app to offer a firmware "update" and
misleads any app that gates on version. `9.9.9` sits above everything, which is
almost certainly why the untagged default was chosen. Keeping the numbers there
and putting the release in the suffix gets both: the app sees a modern watch,
and the build still identifies which release it came from.

Feature negotiation with the phone does not depend on this either way -- that
runs off the `capabilities` bitfield in `system_versions.c`.

Cutting the next one:

```sh
git checkout -b release/1.1 release/1.0     # or from wherever the work landed
# ... land the features ...
git tag -a v9.9.9-r1.1 -m "<what changed>"
git push -u origin release/1.1
git push origin v9.9.9-r1.1
```

Since 2.0 the port sits on `upstream/main`, whose own tags (`v4.37.0`, say)
are what `git describe` finds when ours is missing -- so an untagged build now
reports a plausible-looking upstream version rather than `v9.9.9-dev`. Tagging
the release is what keeps the watch reporting its own.

Tag the **last** commit of the release: `git describe` appends a commit count
to anything further along, so tagging early gives builds a version like
`v9.9.9-r1.1-3-gabc1234`. Check with `git describe --dirty`, and confirm
`GIT_TAG` in `build/src/fw/git_version.auto.h` after building.

A tag that does not match the expected form fails the build outright, and a
lightweight tag (`git tag` without `-a`) is invisible to `git describe`.

## Releases

See the [ESP32-C3 Changelog](esp32c3-changelog.md) for what is in each release.

When cutting one, add its row to the table there and a section describing what
changed, so a build's version can be traced to a list of changes without
reading the log.
