# ESP32-C3 Releases

How this port is versioned, and what is in each release.

## The scheme

One branch per release, named `release/<major>.<minor>`, with a matching
annotated tag `v<upstream>-r<major>.<minor>`, where `<upstream>` is the newest
upstream release the branch contains: `v4.41.0-r2.8` is this port's release 2.8,
built on upstream 4.41.0.

The tag is not decoration: `tools/gitinfo.py` runs `git describe` and bakes
the result into `git_version.auto.h`, so the firmware reports its own version.
`gitinfo.py` parses it as `v<major>[.<minor>][.<patch>][-suffix]`, so the watch
reports the upstream version as its number and keeps the release in the suffix.

### What sees the version

- **The phone app** gets the whole tag. It compares major.minor.patch, then the
  build timestamp, and ignores the suffix. Its feature checks (heart rate
  settings and the like) are all "at least version X", which an upstream
  version passes.
- **Third-party apps** get major.minor.patch from
  `watch_info_get_firmware_version()`, so an app that checks for a minimum
  firmware sees the upstream version the port is built on.
- **Firmware updates.** The app asks an update server for the hardware the
  watch reports and offers anything newer than its version.
  - The C6 presents as `robert_evt`, which the Rebble server only has v4.3
    for, so it is never offered one.
  - The C3 presents as `getafix_dvt2`, a Core watch, so the app asks Core's
    server, which may offer official Core firmware. **Decline it**: it is
    built for a different chip, and the C3 then needs reflashing over USB.

### Before 2.8

Releases up to 2.7 were tagged `v9.9.9-r<major>.<minor>`. 9.9.9 sits above any
real firmware, so nothing was ever offered as an update, but it also gave apps
and the phone a version that says nothing about the code underneath. A 2.8
watch reports a lower number than a 2.7 one; nothing in the phone app or the
firmware refuses that.

### Cutting the next one

Find the upstream base, the newest plain `v<n>.<n>.<n>` tag in the branch:

```sh
git describe --tags --abbrev=0 --match 'v[0-9]*' --exclude '*-*' HEAD
```

Then:

```sh
git checkout -b release/2.8 release/2.7     # or from wherever the work landed
# ... land the features ...
git tag -a v4.41.0-r2.8 -m "<what changed>"
git push -u origin release/2.8
git push origin v4.41.0-r2.8
```

After a rebase onto newer upstream the base moves with it; the release number
keeps counting regardless.

Tag the **last** commit of the release: `git describe` appends a commit count
to anything further along, so tagging early gives builds a version like
`v4.41.0-r2.8-3-gabc1234`. Check with `git describe --dirty`, and confirm
`GIT_TAG` in `build/src/fw/git_version.auto.h` after building. The firmware
keeps 31 characters of it: a release tag fits easily, but a dirty dev build
past one, such as `v4.41.0-r2.8-17-ga7b5ed6e3-dirty`, is cut short.

A tag that does not match the expected form fails the build outright, and a
lightweight tag (`git tag` without `-a`) is invisible to `git describe`. An
untagged build reports the upstream tag it sits on, `v4.41.0-…`.

## Releases

See the [ESP32-C3 Changelog](esp32c3-changelog.md) for what is in each release.

When cutting one, add its row to the table there and a section describing what
changed, so a build's version can be traced to a list of changes without
reading the log.
