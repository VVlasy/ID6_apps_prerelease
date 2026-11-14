# Tuesday at the car: evidence day (S55 car, NBTevo ID6)

Goal: answer four questions, change nothing on the car. Parked, handbrake on, ignition on, iDrive awake.
Everything below is read-only. No install, no writes to any ECU, no flap commands.

| # | Question | Decides |
| --- | --- | --- |
| 1 | Exact firmware, both framework hashes, display size | whether the installer can run, or the unlisted-firmware port is needed |
| 2 | Can the head unit reach the diagnostic gateway with nothing in the OBD port? | whether the MOST fallback branch matters for this car |
| 3 | Does the head unit have the library and server that branch depends on? | whether that branch can even start here |
| 4 | Which engine signals does the S55 answer? | the S55 gauge port: OBD baseline plus which B58 DIDs fail |

## Bring

- Laptop with Python 3.10+, OpenSSH client, this repo cloned. Run the two tools once at home so the Python version is proven: `python3 tools/probe_signals.py -h` and `python3 tools/capture_headunit.py -h` from `source/`.
- Wired ENET cable, USB Ethernet adapter if the laptop has no port.
- Bavarian SSH Client, downloaded in advance, checksum compared against the publisher's.
- The exact `NBTevo_...` code from iDrive's navigation version screen, written down.
- A private output folder outside the repo, for example `~/nbt-tuesday`. Nothing from it goes into git.
- Battery maintainer or plan to run the engine for part of the session. Budget about 90 minutes of ignition on.

## Phase 1: connect and find addresses (10 min)

1. Plug ENET into the OBD port. Note the laptop's `169.254.x.x` address: `ifconfig` on macOS, `ipconfig` on Windows.
2. List neighbours: `arp -an` on macOS, `arp -a` on Windows. Expect two: the diagnostic gateway and the head unit. Bavarian shows the head unit's SSH address as well.
3. Confirm which neighbour is the gateway with one read. Replace `LAPTOP` and `CANDIDATE`:

```sh
cd source
python3 tools/probe_signals.py --local LAPTOP --gateway CANDIDATE --ecu 12 010c
```

Pass: a JSON line with `"reply": "41 0c ..."`. Record LAPTOP, GATEWAY and HEAD addresses on paper. They are three different addresses.

## Phase 2: temporary SSH and the compatibility capture (20 min)

1. Open Bavarian, let it identify the car, confirm it selected the right head unit, choose Enable SSH. Enter the password locally only.
2. First contact, and record the fingerprint it shows:

```sh
ssh root@HEAD uname -a
```

Pass: a line starting with `QNX` and ending in `armle`. If the fingerprint ever changes later in the session, stop.

3. Capture firmware, display and both framework hashes. Add `--legacy` only if ssh refuses the old algorithms. Add `--firmware NBTevo_XXXXXXX` with your code if the tool says the unit does not expose it.

```sh
python3 tools/capture_headunit.py --head HEAD --out ~/nbt-tuesday/capture --include-frameworks
```

Pass: `compatibility.json` in that folder. Compare `firmware` to the three listed profiles `NBTevo_N18092I`, `NBTevo_V20153I`, `NBTevo_Y24073J`. Anything else is the unlisted workflow. Keep the two framework files private; they are the ABI inputs for any build.

4. Four more read-only looks at how the head unit sees the network, saved to files:

```sh
ssh root@HEAD 'cat /opt/sys/etc/nbt_version.txt; /opt/sys/bin/LayerManagerControl get screen 0' > ~/nbt-tuesday/hu_version_display.txt
ssh root@HEAD 'ifconfig -a; echo ---; netstat -rn; echo ---; arp -an' > ~/nbt-tuesday/hu_network.txt
```

## Phase 3: prerequisites of the MOST fallback branch (10 min, read-only)

The branch opens one library by name and talks to one server process. Check both exist on this unit:

```sh
ssh root@HEAD 'ls -l /opt/sys/lib | grep -i dsi; echo ---; ls /opt/sys/bin | grep -i most; echo ---; pidin ar | grep -i most' > ~/nbt-tuesday/most_prereq.txt
ssh root@HEAD 'cat /opt/sys/lib/libsys_dsi_base.cpp-ne.so.4' > ~/nbt-tuesday/libsys_dsi_base.cpp-ne.so.4
shasum -a 256 ~/nbt-tuesday/libsys_dsi_base.cpp-ne.so.4
```

Pass: the library is listed and a MOST server process is running. Record the hash; the branch's constants were derived from one specific unit and the hash is the only way to tell whether yours matches. If either is missing, that branch cannot work on this unit and the question is closed.

## Phase 4: gateway reachability with nothing in OBD (15 min)

SSH goes through the OBD port, so the head unit has to record this itself while the cable is out.

1. Check the tools exist on the unit: `ssh root@HEAD 'which nohup ping arp'`.
2. Start a small logger, note the PID it prints:

```sh
ssh root@HEAD 'nohup sh -c "while true; do date; ping -c 1 GATEWAY | tail -2; arp -an | grep GATEWAY; sleep 5; done" > /tmp/gw_probe.log 2>&1 & echo PID=$!'
```

3. Unplug the ENET cable at the OBD port. Wait two full minutes. Plug it back in.
4. Reconnect and collect, then stop the logger with the PID from step 2:

```sh
scp root@HEAD:/tmp/gw_probe.log ~/nbt-tuesday/
ssh root@HEAD 'kill PID; rm /tmp/gw_probe.log'
```

Reading it: replies and an ARP entry that continue while unplugged mean the gateway stays reachable and the fallback branch is not needed on this car. Replies that stop and an ARP entry that disappears mean this car behaves like upstream issue #8, and the branch is relevant. Ping is a proxy for the diagnostic port, not proof; the final word is the worker itself, later.

## Phase 5: S55 signal probes (20 min, engine idling)

The B58 definitions in the repo are not expected to work on an S55. This phase measures what does. Keep BoostDeck uninstalled and every other diagnostic client closed so the probe has the gateway to itself. Engine idling in P or neutral, handbrake on.

Run A, standard OBD: supported-PID maps first, then live values.

```sh
python3 tools/probe_signals.py --local LAPTOP --gateway GATEWAY --ecu 12 0100 0120 0140 0160 010c 010d 0105 010b 010f 0133 010e 0123 > ~/nbt-tuesday/obd_a.json
```

Run B, more OBD: oil temperature, lambda, load, throttle, ambient, boost control.

```sh
python3 tools/probe_signals.py --local LAPTOP --gateway GATEWAY --ecu 12 015c 0134 0124 0104 0111 0146 0170 > ~/nbt-tuesday/obd_b.json
```

Run C, the repo's B58 DIDs, to document which fail on the S55:

```sh
python3 tools/probe_signals.py --local LAPTOP --gateway GATEWAY --ecu 12 224201 224205 225889 224a49 22580f 2256d7 22586f 224300 > ~/nbt-tuesday/b58_dids.json
```

Run D, transmission:

```sh
python3 tools/probe_signals.py --local LAPTOP --gateway GATEWAY --ecu 18 22da12 > ~/nbt-tuesday/egs.json
```

While they run, write down the cluster's coolant and oil temperature, the outside temperature, and idle rpm. Then repeat Run A once holding about 2000 rpm so the values can be seen moving. A `7f 22 31` reply is a DID the S55 does not have; that is a result, not a failure.

## Phase 6: install decision (5 min)

Rule: install nothing on Tuesday. Reasons: the firmware is probably unlisted until the capture says otherwise, and BoostDeck's gauges would be mostly blank on an S55 until the signal port exists. ShiftDeck would work as is, but it is not worth a first install day. Evidence first, install on a later visit.

Exhaust flap: read-only day. The flap job for this DME is not known yet, so there is nothing to send and nothing to improvise.

## Wrap up (5 min)

- Logger killed, `/tmp/gw_probe.log` removed.
- Bavarian's temporary SSH stays open until the head unit reboots. To close it, hold the volume knob about 30 seconds while parked, then let iDrive come back.
- Unplug ENET, ignition off.

## What to send back

Strip the VIN if it appears anywhere. Link-local addresses and hashes are fine to share.

- `compatibility.json`, `hu_version_display.txt`, `hu_network.txt`
- `most_prereq.txt` and the DSI library hash (keep the library file itself private)
- `gw_probe.log`
- `obd_a.json`, `obd_b.json`, `b58_dids.json`, `egs.json`, plus the cluster readings and rpm you noted

With those I can: add or audit a firmware profile, write the S55 gauge profile from the OBD results, and give a yes or no on the MOST branch for this unit.

## Stop conditions

- The SSH fingerprint changes during the session.
- The head unit reboots on its own: SSH is gone, re-enable with Bavarian before continuing.
- Any probe output you did not expect from a read: pause, save it, continue only with the OBD runs.
