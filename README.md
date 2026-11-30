# Bluetooth Mesh range and delivery test

Target: **nRF54L15 DK**, `nrf54l15dk/nrf54l15/cpuapp`, nRF Connect SDK **v3.4.2**.
Flash the same firmware on **all participating boards** (two by default). Any board can coordinate a test;
the board where you press the start button is called A below. No addresses are
hardcoded. This firmware replaces the earlier button-counter demo.

## Controls

Numbers below match the **physical DK labels**, starting at zero.

| Button on A | Action |
| --- | --- |
| **0** | Start a single-sender test: A receives, B sends. |
| **1** | Start an all-sender test: every participant sends and receives. |
| **2** | Print the retained results; on the coordinator, retry missing remote results. |
| **3** | Select the next rate: **1 -> 8 -> 10 -> 20 -> 50 -> 1 Hz**. |

For Button 0, A is the receiver/coordinator where you press the button; B is the
other board. In a three-node build, B is the peer with the lower unicast address
and C also receives. `PARTICIPANT` and `RUN` lines print each node's role.

Default: **1 message/s per sender, 60 seconds, 60 scheduled messages per sender**.
Select **8 Hz** for one message every **125 ms**, or **480 messages per sender**
per run. From the default 1 Hz, press Button 3 once, confirm `Selected rate=8`,
then press Button 0 on the receiver for a single sender. Update all participants to this build
before using 8 Hz; older builds reject that rate during setup.
One sender at 8 Hz matches the aggregate application message rate of eight
senders at 1 Hz with the same payload size. It does not reproduce eight radios'
collisions, independent timing, source addresses, locations, or relay traffic.
The supported participant count remains two or three; in all-sender mode, 8 Hz
is per sender (16 messages/s total with two boards).
Select 10 Hz for 600 messages per sender and finer loss resolution.
The selected rate is printed to the console and distributed by A; you do not need
to press rate buttons on B/C. At 20 Hz there are 1,200 messages per sender, and at
50 Hz there are 3,000. These are offered test rates, not guaranteed radio capacity.
Rate selection resets to 1 Hz at reboot. Buttons 0/1/3 are ignored while busy.
Button 2 on a non-coordinator prints only that board's own retained result.

## Build and flash

From PowerShell in this application directory:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\flash.ps1
```

**Connect one intended DK at a time** and repeat the flash command for every participant.
Alternatively select a debugger using `-DeviceId <serial-number>` on `flash.ps1`.
The build helper loads the installed SDK environment, uses the source junction
`C:\ncs\tmp\capstone_mesh\mesh_data` to avoid spaces in the source path, and writes
artifacts under `C:\ncs\tmp\capstone_mesh\build`. The flash helper programs the last
built image with `--no-rebuild`.

**Omit `-Erase`** for this update. The model IDs/composition are unchanged, so saved
provisioning, AppKeys, publication and subscriptions can be retained. Flash this
version on all participants: v4 makes the Button 0 coordinator the receiver and
cannot be mixed with earlier protocol versions.
A version mismatch aborts setup before a valid measurement starts.

Open A's application serial port at **115200 baud, 8N1, no flow control**. Startup
should say `Starting Mesh Range Test v4` and list the four button actions.

## Mesh configuration

For already provisioned boards, retain the existing network. For new boards,
provision each **Mesh Data** device in the same nRF Mesh network, following the
SDK helper's OOB authentication prompts. Allow the app to allocate unique
unicast addresses. Create group **Data / 0xC000**.

On **every board**, configure the first element's vendor model
**Company ID 0x0059, Model ID 0x1234**:

| Setting | Value |
| --- | --- |
| Bound AppKey | Same existing network AppKey on every board |
| Publication destination | `Data / 0xC000` |
| Publication AppKey | Same bound AppKey |
| Publication TTL | `5` |
| Publication period | **Disabled / 0** |
| Publication retransmit count | **0** |
| Friendship credentials | **Disabled** |
| Subscription | `Data / 0xC000` |

These are vendor-model settings, not Config Server/Health Server settings or
merely phone-side group membership. The configured publication group/key/TTL are
used by the test; other ordinary group addresses also work if shared by all nodes.
The application refuses new tests when the publication settings conflict with
test pacing (periodic publication, publication retransmissions or friendship credentials).
Disable Health Server periodic publication as well for a quiet baseline.

The firmware stores up to **four AppKeys and four bindings per model**, but only
**one group subscription per model**. If a subscription slot is occupied, remove
the unwanted subscription, add `0xC000`, and read it back from the node.

## Running a test

1. Start with all participating boards nearby, powered, and configured as above.
2. Connect A to your laptop and start serial logging. Disconnect the nRF Mesh
   phone connection once configuration is finished.
3. Select a rate with Button 3 if needed; press Button 0 on A to receive from B,
   or Button 1 for all senders.
4. A discovers the other participants using the group, confirms their roster,
   then sends a start countdown and waits for acknowledgements. Setup uses bounded
   retries. `ABORT` means there is **no valid test**; resolve the missing participant
   or configuration issue before retrying.
5. Wait through `COUNTDOWN` (3 seconds), `RUN` (60 seconds), and `DRAIN` (5 seconds for late data).
   Each node then prints its own results. A requests B/C's results by unicast.
6. Wait for `FINISHED`. Normally results arrive roughly **73–78 seconds** after the
   button press; collection can take up to 20 seconds after the drain period when
   replies are missing. Save the run ID and location before moving the boards.

Do not press another start button during a run. Do not change mesh
configuration during a run. A new accepted run replaces the previous result;
**only the latest run is retained in RAM** and reboot clears it. Mesh credentials
and configuration still survive reboot.

For a sender power-off experiment, keep both boards powered through setup and
wait for `RUN` before switching B off. Keep A powered: its live `rx_unique` stops
increasing, and after the drain it prints its own `RX_RESULT` with the missing
count and average RSSI. For example, 10 received out of 60 scheduled means 50
missing. B's summary is unavailable and `FINISHED` reports `incomplete`, but A's
completed local measurement is retained. Rebooting B clears B's own result.

`RESULT_UNAVAILABLE` means a remote summary was not retrieved, **not 100% data loss**.
Bring that board back into range while keeping it powered and press **Button 2 on A**.
Only missing result fields are requested again. Alternatively press Button 2 on
that board while reading its own serial port.

With single-sender mode, A (and optional C) expects 600 messages from B at 10 Hz.
In all-sender mode, each board expects 600 from each other participant. Self-reception is
excluded. Receive-only nodes can still relay; single-sender mode does not turn Relay off.

## Saving and reading results

Use your terminal's logging feature or close the terminal and run:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\capture.ps1 -Port COM7
```

Replace COM7 with **A's application port**. The helper prints and records output to
a timestamped file in `logs/`. Ctrl+C stops it and closes the port. Optional flags:
`-OutputFile .\logs\outdoor-20m.log` and `-DurationSeconds 120`. Only one program
can open a serial port at a time. Logging does not start the test; use the buttons.

During `RUN` and `DRAIN`, each board prints a local `TEST_PROGRESS` line about
once per second, starting one second into the run. For example:

```text
TEST_PROGRESS,run=12345678,node=0x0001,phase=RUN,elapsed_s=10,attempted=0,send_errors=0,schedule_skips=0,rx_queue_drops=0,rx_unique=79,rx_expected=480,rx_duplicates=0
```

All counters are cumulative for the current run. `send_errors`, `schedule_skips`,
and `rx_queue_drops` have the same meanings as in `TX_RESULT` below.
`rx_unique` and `rx_duplicates` are totals across the other participating senders;
`rx_expected` is the total expected for the **entire run**, not just elapsed time.
Do not interpret `rx_expected - rx_unique` as live packet loss: many messages may
not have been sent yet, and others may still be in flight. Final `RX_RESULT`
rows report confirmed missing messages after the drain window.

These updates use only the local serial console and add no mesh messages.
Capture the receiver's port for live receive progress/queue drops, and the
sender's port for live send errors/skips. Remote results are still collected by
the coordinator after the test. Updates stop at completion or abort and counters
reset for each new run. This is summary logging, not a per-packet trace.

Each result is a comma-separated, named-field line suitable for importing or parsing:

```text
TX_RESULT,run=12345678,node=0x0002,mode=single,rate=10,planned=600,attempted=600,send_errors=0,schedule_skips=0,rx_queue_drops=0
RX_RESULT,run=12345678,src=0x0002,dst=0x0001,expected=600,unique=591,missing=9,loss_pct=1.50,duplicates=0,longest_gap=3,avg_rssi_dbm=-65.5,rssi_samples=591
```

`TX_RESULT` fields:

- `planned`: scheduled messages for this sender (zero for receive-only nodes).
- `attempted`: calls made to the mesh send API.
- `send_errors`: immediate failures returned by that API, already included in attempted.
  Successful submission is **not** proof of radio transmission or delivery; asynchronous
  controller failures are not separately counted by this prototype.
- `schedule_skips`: missed scheduling slots. The application does not send catch-up
  bursts. At completion, attempted + schedule_skips equals planned.
- `rx_queue_drops`: incoming test-data events dropped by the local application queue;
  nonzero values indicate a local processing limitation, not just radio range.

`RX_RESULT` is per direction. `unique` counts each application sequence number once;
`missing = expected - unique`, including leading/trailing losses and completely absent
senders. `loss_pct = 100 * missing / expected`, shown to two decimal places (truncated).
`duplicates` counts duplicate application deliveries, not all duplicate radio packets
discarded by the mesh stack. `longest_gap` is the longest consecutive missing sequence.
Reordered arrivals within the receive window can fill gaps before final calculation.

`avg_rssi_dbm` is the arithmetic mean of the RSSI readings in dBm from the first
accepted delivery of each unique test DATA sequence. It is shown to one decimal
place, truncated toward zero (not an average of linear power). `rssi_samples`
is the number of valid readings used. Missing messages, duplicate deliveries,
control traffic, and unavailable/out-of-range RSSI readings are excluded.
If no valid readings exist, the fields are `avg_rssi_dbm=NA,rssi_samples=0`.
The receiver captures RSSI from the stack's `recv_rssi` metadata; the eight-byte
test DATA payload is unchanged. Both local and coordinator-collected results
include the average, and Button 2 reprints it with the retained result.
RSSI describes the last radio hop when relays are involved, not necessarily
the direct link from the original source. No per-packet serial logging is used.

Loss uses the **scheduled-message denominator**. It includes local send errors,
scheduling skips and receiver queue loss. Check the corresponding TX_RESULT and
receiver queue counters before attributing a result to radio conditions.
Repeating Button 2 can repeat printed rows; identify rows by run + source + destination.
Use the coordinator log's `FINISHED`/`ABORT` status to judge whether the run was confirmed.

## Distance and load experiments

- Establish a close-range baseline at 1 Hz, then 10 Hz, with one sender and then all senders.
  Repeat at 20/50 Hz to identify local/traffic limitations before increasing distance.
- Move to marked positions, keep boards stationary for each run, and repeat each
  scenario three times. Record rate, location/distance, obstacles, orientation,
  antenna height and Relay settings. The firmware does not know physical distance.
- For **direct links with three participants**, disable Relay on every node using
  the app, then disconnect the phone. All three must still be reachable for setup.
- For a **relay comparison with three participants**, enable Relay on C and put it
  between B (sender) and A (receiver). Retain TTL 5. Compare the same position/rate
  with C's Relay setting off and on, while leaving C powered for setup.
  B is selected as the peer with the lower unicast address.
- The default `MT_NODE_COUNT` in `src/mesh_test.h` is **2**. For three boards,
  change it to 3, rebuild and flash the same build on every participant.
  Setup aborts if any required participant is absent.

Setup requires bidirectional control connectivity. At extreme range a test may
fail to start; record **setup failure**, not a fabricated 100% loss measurement.
The three-node mode accepts exactly two discovered peers; use a separate group if
additional test boards are present. Groups containing many nodes are outside this prototype.

## Finding the range where loss begins

1. Flash v4 on all participants and confirm the shared publication/subscription
   settings above. Disconnect the phone after configuration.
2. For a direct-radio test, disable Relay on every board in nRF Mesh. Keep all
   participants powered because setup requires all participants.
   Keep A fixed and move B (and optional C) to each measured distance.
3. Start nearby at 1 Hz with Button 0 on A. Repeat with 10 Hz selected using Button 3;
   keep rate, relay settings, antenna height and orientation fixed as you move.
4. At each distance, press Button 0 and save `TX_RESULT` and `RX_RESULT` after
   `FINISHED`. Repeat at least three times. Record actual distance manually.
5. Record the last distance with zero observed loss and the first with repeatable
   nonzero loss. Loss can vary with position; it need not increase monotonically.
   At 1 Hz one missed message is 1/60 (1.67%); at 10 Hz it is 1/600 (0.17%).
6. Check `send_errors`, `schedule_skips` and `rx_queue_drops` before attributing
   missing messages to range. If setup aborts, record **setup failure**. If a
   report is unavailable, bring the board back into range while powered and use
   Button 2 to retrieve it.

`loss_pct` measures missing application messages after the configured mesh
network/relay repetitions. Test DATA has no application acknowledgement or retry;
setup/result retries do not fill in missing test messages. This is not a count
of every lost individual over-the-air transmission. Zero loss in a finite run
means zero *observed* missing messages under those conditions.

## Implementation and limits

`src/mesh_test.c` is the portable protocol and statistics engine; `src/main.c`
adapts it to Zephyr. Bluetooth callbacks copy data to a bounded 64-entry queue
and setup/result
messages to a separate 16-entry control queue. A dedicated thread owns all test
state and services controls first. `CONTROL_QUEUE_DROPS` reports control queue
overflow after the test becomes idle; data queue drops remain in `TX_RESULT`.
Per-packet serial logging is disabled to
avoid distorting the measurement. Timing uses absolute scheduled slots and
approximate per-node offsets; the countdown is not clock synchronization and
does not support accurate one-way latency measurements.

Data remains **eight application bytes**, excluding the three-byte vendor opcode
and mesh/security overhead:

| Byte offset | Size | Field in this range test |
| --- | --- | --- |
| 0-3 | 4 | Simulated 32-bit measurement; its bit pattern is the random run ID |
| 4 | 1 | Simulated battery percentage, fixed at `100` |
| 5 | 1 | Status flags: `0x03` = valid + simulated |
| 6-7 | 2 | Little-endian packet counter, starting at zero for each run |

In the eventual scale application the first field can be a signed `int32_t`
measurement in milligrams. In this test it is a placeholder constant within each
run; using the run ID as its exact bit pattern lets receivers reject stale packets
without adding bytes. It is not a real sensor reading. The counter supports all
current runs (maximum 3,000 messages). Source addresses already identify senders.

Tare, zero and calibrate are **future application commands**, sent under separate
vendor opcodes; they do not need to occupy bytes in every measurement message.
This firmware stays a range/loss test and does not implement those operations.
Control/result messages retain their eight-byte run-ID/control-value format.
Protocol version 4 is checked during setup; flash every participant with v4.
The application counter is separate from Mesh's security sequence number.

The test uses explicit model sends with the saved publication group/key/TTL. There
are no application data acknowledgements or retries and no segmented data packets.
Existing mesh network/relay retransmissions remain enabled. This measures application
delivery with those settings, not individual radio-packet error rate. Test control
and result queries are outside the data window; normal mesh beacons and configured
stack traffic still exist.

If start acknowledgements are missing, A cancels and marks the run invalid. As with
any lossy network, an unreachable peer can miss cancellation and briefly run alone;
its local result must not be treated as a confirmed coordinated test. Setup states
expire automatically, and A does not produce a valid loss result for aborted runs.

If saved composition settings are incompatible with older experimental firmware,
reset the affected node through nRF Mesh while connected, then reprovision. A full
erase is only a fallback when intentionally discarding mesh credentials:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\flash.ps1 -Erase
```

Company ID `0x0059` belongs to Nordic and is used only for this local prototype.
A released product needs the appropriate assigned Company ID and protocol IDs.

## Validation

Run `build.ps1` for the two-node nRF54L15 firmware. The current image is written
to `C:\ncs\tmp\capstone_mesh\build\mesh_data\zephyr\zephyr.hex`.
Host simulations verify the protocol, but radio range and packet loss still need
on-hardware testing. No firmware is flashed automatically by the build or tests.

The deterministic C simulation in `tests/test_mesh_test.c` executes the same engine
used by the firmware. It covers single/all senders at every rate, leading/trailing
losses, reordering, duplicates, setup/acknowledgement failures, control retries,
missing and later retrieved summaries, local send failures, scheduler stalls,
old messages, mismatched keys, extra participants and receiver queue drops.
Receiver-initiated tests also cover a different coordinator address and powering
off the sender after 10 messages, leaving the receiver to report 50 missing.
It also verifies the measurement/battery/flags/counter wire format, rejects
malformed or stale data, and rejects old protocol versions before measurement.
RSSI tests cover per-direction averages, signed decimal output, duplicates,
unavailable readings, missing messages, remote collection, and reset between runs.

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\test.ps1
```

This runs two- and three-node simulations. It uses the portable TinyCC compiler
downloaded from the [official releases](https://download.savannah.gnu.org/releases/tinycc/)
under `C:\ncs\tmp\capstone_mesh\test-tools\tcc`; no system installation is required.
`-Compiler <path>` accepts another compatible native C compiler.
The simulator validates protocol logic, not radio behavior. On-hardware startup,
button operation, timings, loss measurements and result retrieval still need a
smoke test on all participating boards after flashing.

References: [Zephyr mesh access layer](https://docs.zephyrproject.org/latest/services/connectivity/bluetooth/api/mesh/access.html),
and the installed `C:\ncs\v3.4.2\nrf\samples\bluetooth\mesh\chat` reference.
