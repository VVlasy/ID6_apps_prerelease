# Plugin resources on the head unit: limits and run-time pictures

Findings from building a picture-heavy menu on one car: a standalone Exhaust Flap menu that lives in a fork, not in
this repository (the links to its sources below point there). Each item says how it was measured and what is still
open. Nothing here was checked on a second head unit.

Test unit: NBT Evo, split-node (`hu-jacinto` / `hu-omap`), firmware `NBTevo_Y24073J`, iDrive 6, 1280x480.

## 1. The image archive must stay under 1 MiB

An app's `ImageDBFile` archive is loaded only when it is smaller than 1 MiB (1,048,576 bytes). A larger one is dropped
whole: every `imageIdModel` of that app shows nothing, while text, buttons and lists keep working. Nothing on the screen
points to the cause.

Measured with one build, the archive's size the only difference:

| Archive | Result |
|---|---|
| 999,681 bytes | images shown |
| 1,010,459 bytes | images shown |
| 1,095,810 bytes (the 1,010,459 one plus one unused PNG) | no images |
| 1.35 MB to 4.2 MB (five other builds) | no images |

`HmiMain3D` carries the matching messages: `Resource too large. type: %d size: %d`,
`"CHmiIntegrator: resource file too large!" && false`, `Warning: PluginApp %d failed to load image db.`

Not the cause, each ruled out separately: the number of images (BoostDeck's archive has 906), their dimensions, RGB
versus RGBA PNGs, the id range, the zip layout. The exact threshold between 1,010,459 and 1,095,810 bytes was not
bisected; 1 MiB is the round number inside that window.

The generator of that menu refuses an archive over 1,000,000 bytes (`ARCHIVE_LIMIT` in
[make_exhaust_flap_app.py](https://github.com/VVlasy/ID6_apps_prerelease/blob/bfacdbc97a635168bc0e5f88ef3bef80a10d16fc/source/tools/make_exhaust_flap_app.py)).

## 2. Ids in a description should be unique across element kinds

A description in which actions reused the ids of models (51..53, 65..69) and OPTION buttons reused the ids of actions
(41, 42) made the head unit sit on its start screen much longer. With every id used once, whatever the element
(action, model, component, state), the start was normal again. The image archive was over 1 MiB in both cases, so the
slow start belongs to the ids, not to the archive.

Evidence is one car and three builds with shared ids against builds without; which of the shared ids matters was not
isolated. BoostDeck already keeps its ranges apart (actions 2000+, models 5000+). The Exhaust Flap generator
checks this (`check_ids`).

## 3. Pictures from files at run time (`raImageModel`)

A plugin can show a picture it reads from a file while it runs. The image archive is not involved, so its limit is
not either.

Description:

```xml
<raImageModel id="70" />
...
<image id="234" model="70"> ... </image>
```

Plugin, with the unit's own libraries (`_ZN3bmw5ImageC1ENS_11BasicStringIcEE` in `libCoreFramework.A.so`,
`_ZN3bmw9PluginApp11updateModelEjRKNS_5ImageE` in `libAppFramework.A.so`):

- `bmw::Image(bmw::BasicString<char> path)` opens the file and reads all of it (`Image::load`, 0x800 bytes at a time).
  There is also `bmw::Image(const unsigned char*, unsigned)` for bytes already in memory.
- `bmw::Image` is 32 bytes: the path (`BasicString`, +0), a `BufferStream` (+4, 24 bytes), a "loaded" flag (+0x1c).
  It has no exported destructor. Destroy the `BufferStream` (`_ZN3bmw12BufferStreamD1Ev`) and then the path string,
  as the constructor's own unwinding does.
- `PluginApp::updateModel(unsigned model, const bmw::Image&)` hands the picture to the HMI. It is a thin forward to
  the connector (vtable slot 20), like `setProperty` (slot 30).

[exhaust_flap.cpp](https://github.com/VVlasy/ID6_apps_prerelease/blob/bfacdbc97a635168bc0e5f88ef3bef80a10d16fc/source/native/src/plugins/exhaust_flap.cpp) looks the three symbols up with `dlsym`, so a framework
without them still loads the plugin.

Measured on the test unit, 750x352 RGBA PNGs of 27 to 157 KB:

- They are drawn in an `image` component like archive images, above components listed before it.
- `updateModel` returns after about 38 ms on average, 58 ms at most, so about 25 pictures a second is the ceiling at
  this size. A 24-frame animation over 0.96 s showed 22 frames.
- Reading the files while the animation plays made it jerky. Reading all frames into `bmw::Image` objects first
  (24 frames, about 3 MB, 0.4 s) and choosing the frame by the clock made it smooth.

Open: `HmiMain3D` has `[RemoteAppImageModel] Image data (%u Bytes) too large! (Model %u.%u)`, so there is a size limit
per picture. Its value is not known; 157 KB passes. JPEG was not tried.

## 4. Component properties at run time

`PluginApp::setProperty(component, property, const Parcel&)` with `Parcel(bool)` works for property 1 (enabled),
2 (selectable) and 3 (visible), on buttons and on `image` components. A disabled button is drawn in RGB 152/165/169.

`Parcel` is an untyped byte buffer: `Parcel(bool)` writes one byte, `Parcel(int)` four bytes, high byte first. The
libraries also export `setPropertyWithMap`, `invalidateComponent` and `validateComponent`; none of them was tried, and
neither was a position property (20, 21) at run time.

## 5. SSH: about 40 sessions a minute

The unit starts `sshd -i` from `inetd`. An installer that opened four sessions per file was refused from the eleventh
file on (`ssh` exit 255) and for a while after. QNX's inetd has a spawn limit of 40 per 60 seconds; the refusal
fits it, the log line itself was not read. Sending all files through one session avoids it
([idd_put.c](https://github.com/VVlasy/ID6_apps_prerelease/blob/bfacdbc97a635168bc0e5f88ef3bef80a10d16fc/source/native/src/tools/idd_put.c) receives a stream of files and checks each by SHA-256; `--send` streams
files out the same way).

## 6. Small things

- The unit has no `head`; `sed` and `tail` are there.
- On this unit the HMI's program is `/opt/hmi/bin/HmiMain3D` (57 MB), not under `zipped/`.
- The element names a description may use can be read from that file as plain text (`raDataModel`, `imageIdModel`,
  `raBoolModel`, `raImageModel`, `raIntModel`, `raListModel`, `raGaugeModel`, `textIdModel` are all present).
