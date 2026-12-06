# SkyBridge 1.0.0

SkyBridge is a Windows x64 SKSE plugin for sending compact messages between
nearby Skyrim players connected through PlayerHub. A mod can use it to announce
a shared object, exchange state and react to actions. Each client runs its own
copy of the consumer mod.

## Installation

Install SkyBridge with your mod manager. Both players need SkyBridge 1.0.0 and a
compatible PlayerHub installation with the pose API. Use the SKSE and Address
Library versions for your Skyrim SE or AE runtime. The PlayerHub integration is
unavailable on VR. SKSE Menu Framework provides SkyBridge's Online,
Translations and Debug tabs.

- **Online** shows the current session state and controls passive listening,
  startup, wake-on-send and the optional inactivity timeout.
- **Start when the game loads** is the persistent startup preference. Switching
  the Bridge on or off from Online changes the current game session.
- **Passive listening** allows a newly discovered announcement to wake the
  Bridge. It works for installed consumer mods that register a matching rule.
- **Debug** enables queue, scheduling and pose diagnostics in `SkyBridge.log`
  under the SKSE log directory.

SkyBridge 1.0.0 requires consumer DLLs built against this SDK. Install
SkyBilliards 0.2.94 or a newer compatible build. Update SkyTV separately.

## Start an integration

Copy `SDK/API.h` from the release into your Windows x64 C++ project. No import
library is required. Use the SDK from Skyrim's game thread, including calls
triggered by a menu. If the menu runs elsewhere, dispatch them with SKSE's task
interface. Register channels and receive rules during game-thread initialization
when the Bridge DLL is available, even while the Bridge is disabled. Retry
initialization later if the DLL is unavailable at the first opportunity.

### Register a channel

```cpp
#include "API.h"

const auto* bridge = SkyBridge::Get();
if (!bridge) return;

const auto channel = bridge->registerChannel(42, "example.switch-sync");
if (!channel) return;
```

`Get()` returns null if the DLL or its ABI is unavailable. ABI 1 is the
layout of the public function table, independent of the version of your mod.
`registerChannel()` returns zero for an invalid ID, an unavailable channel or
an ownership conflict. Repeating the same registration returns the same handle.
Handles are local to this process and last until Skyrim exits.

| Channel | Use |
| --- | --- |
| 10–25 | Private. IDs start with `skybridge.private.`. |
| 12 | SkyTV, using `skybridge.private.skytv` |
| 13 | SkyBilliards, using `skybridge.private.skybilliards` |
| 26–255 | Public integrations |

Use a stable ID of 1–80 lowercase ASCII letters, digits, periods, underscores
or hyphens. Coordinate your public channel number before shipping. Channel 42
here is a placeholder. Registration only detects conflicts on the local PC.
All clients of your mod must use the same channel number and message format.

### Define how announcements are received

```cpp
// Incoming kind 1 matches any payload and can wake passive listening.
const SkyBridge::ReceiveRule announce{1, SkyBridge::Priority::Discovery, 0, 0, 1};
if (!bridge->addReceiveRule(channel, &announce)) return;

// Treat incoming kind 2 as critical only if payload bit 0 is set.
const SkyBridge::ReceiveRule critical{2, SkyBridge::Priority::Critical, 1, 1, 0};
if (!bridge->addReceiveRule(channel, &critical)) return;
```

Rules match when the kind is equal and `(data & mask) == value`. The first
matching rule determines incoming priority and whether it can wake the Bridge.
Add specific rules before broader ones. Unmatched messages have normal
priority. Each channel can register up to 32 rules. Repeating an identical rule
succeeds and keeps its order. Registration lasts until Skyrim exits.

Wake is reserved for actual discovery announcements. After the first
announcement from a given actor, channel and session, repeats count as the same
announcement until that tuple goes quiet and expires. An outgoing discovery
priority alone does not set a wake flag on the wire. Incoming rules must be
installed by the receiving mod.

### Check status and wake for a user action

```cpp
const auto status = bridge->status();
if (status == SkyBridge::Status::Disabled) {
    // Example: the player just pressed Share.
    if (!bridge->requestEnableForSend()) return;
}
if (bridge->status() != SkyBridge::Status::Active) return;
```

`status()` returns `NoGame`, `Disabled`, `PlayerHubUnavailable`, or `Active`.
`requestEnableForSend()` honors the player's wake-on-send preference and
returns true only when the Bridge is active. Call it for deliberate actions,
such as pressing Share, rather than from a background broadcast loop.

### Queue a message

```cpp
const SkyBridge::Message message{1, 100, 7};
const SkyBridge::SendOptions options{SkyBridge::Priority::Discovery, 0};

if (bridge->ready(channel)) {
    const auto result = bridge->send(channel, &message, &options);
    if (result == SkyBridge::SendResult::Queued) {
        // Accepted locally.
    }
}
```

`ready()` checks whether the channel can currently queue a message. Calling
`send()` directly is also valid. `send()` returns `Queued`, `InvalidChannel`,
`InvalidPacket`, `Inactive` or `QueueFull`. A null options pointer uses normal
priority and no owner hint. Keep the packet to retry later if it could not be
queued. For delivery confirmation, define an acknowledgment in your protocol.

| Field | Range |
| --- | --- |
| `kind` | 1–15 |
| `session` | 1–65,535 |
| `data` | 0–34,359,738,367 (35 bits) |
| `priority` | Discovery, Normal or Critical |

Use the same session number for messages belonging to a shared object.
`distanceActor` can be the local FormID of the remote session owner.
It is a scheduling hint. Packets remain visible to compatible nearby clients.
Use the same owner hint on packets whose order must be preserved.

### Receive messages and keep active sessions awake

```cpp
SkyBridge::ReceivedPacket incoming;
while (bridge->receive(channel, &incoming)) {
    if (incoming.kind == 1) {
        // Update discovery with incoming.actor and incoming.session.
    }
    if (incoming.kind == 2 && playerIsUsingSharedSwitch) {
        bridge->markActivity(channel);
        // Apply the update to the shared switch.
    }
}
```

`receive()` returns false when there is nothing to read or the channel is
unavailable. `actor` is the sender's local FormID on this receiving client.
`serial` is a wrapping transport value and is not a durable message ID. Use
your own sequence number for application-level ordering or acknowledgments.
`markActivity()` resets the Bridge's inactivity timer when the handle is
valid and the Bridge is active. Call it during real use, such as a shared
session the player is participating in.

### Supply positions and clear queues

```cpp
const std::uint32_t remoteOwner = incoming.actor;
// Use the shared object's complete position, decoded by your mod.
bridge->setSessionPosition(channel, incoming.session, remoteOwner, x, y, z);

// Actor 0 records a session-wide position, useful for a local shared object.
bridge->setSessionPosition(channel, localSession, 0, localX, localY, localZ);

// Discard pending and unread messages for one session.
bridge->clear(channel, localSession);

// Discard every queued session on your own channel.
bridge->clear(channel, 0);
```

`setSessionPosition()` returns false for invalid inputs or a full position
cache. Coordinates are Skyrim world units. Refresh current positions
periodically. Hints expire after about two minutes of inactivity and are
cleared when the Bridge resets. `clear()` discards queued messages; an already
transmitting pose may finish. Clearing queues does not remove registrations.

See `SDK/SwitchExample.cpp` for a complete consumer example.

## Transport and testing

All channels share one outgoing pose stream per player. The hold is 250 ms
with a 75 ms gap, so the nominal maximum is roughly three packets per second
under ideal conditions. The receive scan looks for up to 64 compatible nearby
actors within 4096 Skyrim units. Replication, animation and frame timing affect
delivery. Keep messages compact and send state changes as needed.

Every channel has space for four pending sends and 64 unread receives. A full
outbound queue rejects the new packet. A full inbox drops the oldest buffered
packet. The scheduler keeps order within a queued session and owner, and uses
priority, distance and time waiting to choose between groups. Its distance
bands are 350, 800, 1200, 2048, 3072 and 4096 Skyrim units. Unknown positions
can fall back to the sender or owner position when available. Debug logs show
queue overflow and transmit scheduling.

On two PCs with PlayerHub connected, register the same public example channel
on both. Disable the Bridge on the receiving side with Passive Listening
enabled. Trigger Share on the other PC. Verify the receiver wakes and sees the
announcement, send a state change back, then fill one channel's queue in a
single game-thread callback and verify that the fifth valid send reports
`QueueFull`. Test this alongside a live SkyBilliards session to check that
channels are isolated.

## Source build

The SkyBridge target uses `SharedBridge/Transport.cpp` and publishes
`SharedBridge/API.h`. The historical `SkyBridge/` test harness is separate.
Build from the repository root or the release archive's `Source/` directory. Use Visual Studio 2022,
Windows SDK, CMake 3.21+ and vcpkg. Point `COMMONLIB_SOURCE_DIR` at the pinned
CommonLibSSE NG checkout (commit
`9955ae3b18dd0aedbebb58fa207a4b7180eb6d67`) and initialize its submodules.

```powershell
& "$env:VCPKG_ROOT/vcpkg.exe" install spdlog directxtk rapidcsv --triplet x64-windows-static-md
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --config Release --target SkyBridge
```

Third-party notices are included in `Licenses/`. The project source is
licensed under GPL-3.0-or-later.
