# DPLMP
Multiplayer Mod for Driver: Parallel Lines

## Running a server

Build with CMake 3.30+, Ninja and a C++17 compiler. The first configure fetches ENet and Lua.
The Linux release archive includes the executable, server.ini and the sandbox package.

```sh
cmake --workflow --preset unix-server-release
cd build/unix-server-release/Server
./Server
```

For Windows use the `win64-server-release` preset. Run the executable from the extracted directory or pass the path to an INI file as its first argument. Package directories are relative to the INI file. Allow inbound UDP on the configured port. Stop with Ctrl+C.

| Setting | Default | Meaning |
| --- | --- | --- |
| port | 7126 | UDP port |
| era | 06 | Set `78` for 1978 or `06` for 2006. Restart the server after changing it. |
| tick_rate | 20 | Simulation ticks per second, 1–60 |
| max_players | 32 | ENet peer limit, 1–128. Actual game pools may be smaller. |
| radius | 150 | Ownership range in world units for unoccupied vehicles and NPCs |
| packages | sandbox | Comma-separated directory names, up to 32. Leave empty to run without game rules. |

## Joining

Use matching launcher, client and server builds. The launcher queries the server on its UDP port before starting the game. The client loads the selected world and confirms it when joining. If the server changes eras during loading, relaunch from Direct Connect. Offline developer mode keeps its own era selection.

Build `cmake --workflow --preset client-release` on Windows with Visual Studio 2022, Win32 C++ tools, the .NET SDK and .NET Framework 4.8 targeting pack. Extract the client archive together. Select the game executable in Settings, enter a name and use Direct Connect. Developer mode stays offline. The existing launcher selects the Steam or direct launch path. The native bindings target the supplied PC builds and need in-game testing on both.

### Testing with two clients on one PC

1. Extract the client and server into separate writable folders. Run Server.exe with the default sandbox.
2. In Launcher.exe open Settings, select the game and enable **Local testing** before launching either client.
3. In Direct Connect use 127.0.0.1 and port 7126. Enter a name, press Play and wait for the first game to load.
4. Return to the same launcher, change the name and press Play again. The client requests two windowed views titled DPLMP [1] and DPLMP [2]. The second profile uses My Games/DPLMP-2.
5. Confirm that each player sees the other. Spawn a car with F7 in one window and check it in the other.

Close both games and uncheck Local testing to restore normal launch behavior. Steam may decline a second launch. Use the GOG build for local testing if that happens.

Only connect to trusted servers. ENet does not authenticate the server or encrypt traffic. Downloaded Lua has a limited API, but it can still consume resources and direct game engine operations.

Tap **E** to drive or hold **E** for half a second to take the nearest free passenger seat. The server reserves the seat for up to eight seconds while the character walks toward the door. Seat selection uses the model’s seat positions and the vehicle’s full orientation. Passengers take the reserved seat when the native boarding animation finishes and can aim and fire without steering. Press **E** to leave. Hold **Left Shift** to see names, IDs and health for your instance. Use the arrow keys to page through a long list. Press **Y** to chat with players in your instance, **Enter** to send or **Escape** to cancel. Names appear above nearby players. Chat and spawn menus block gameplay input while open.

The sandbox uses **F7** for vehicles, **F8** for equipment and **F9** to teleport to one of the server’s spawn points. F9 moves only your character and keeps your health and equipment. The menu and the server both restrict equipment to the active era. Press the key once, cycle with Left/Right, then press the same key to confirm. F7 previews each model locally. Escape, Backspace, changing menus, losing focus or dying cancels the preview. Confirming removes it before requesting a vehicle from the server. Each player can have one synchronized vehicle. The map shows labeled player arrows and a circle for your own car, even when someone else drives it. The server chooses a random spawn and skin, respawns after three seconds, and broadcasts a clock running at 30 game seconds per real second. All these rules live in [sandbox](Server/packages/sandbox).

## Writing packages

Create `packages/my_mode/server.lua`, `packages/my_mode/client.lua` or both and add `my_mode` to the INI. Restart to reload. The client receives only client.lua, in memory for that session. Each file is a separate Lua 5.4 state with restricted base, math, string, UTF-8 and table functions. File access, module loading, bytecode loading and debug facilities are unavailable. Limits per state are 64 KiB of source, 4 MiB of Lua allocations and 200,000 Lua instructions per callback. An unhandled callback error disables that script. Use tick timers for delayed work.

Both sides can call `era()` to get the numeric year, 1978 or 2006.

### Server Lua

Callbacks are `onJoin(player)`, `onLeave(player)`, `onDeath(player)`, `onVehicleHit(player, vehicle, speed)`, `onTick(seconds)` and `onPacket(player, tag, bytes)`. The sender comes from the connection. Validate every request. IDs are numeric, shared between players and entities. Angles use radians. Player spawns and scripted teleports are authoritative. The sandbox uses `onVehicleShot(car, source, model)` and `onExplosionHit(id, source, distance)` to apply damage.

The driver reports native crash effects. The server verifies vehicle ownership and seat occupancy, limits repeated events and calls `onPassengerCrash(player, vehicle, intensity, duration)` for each living passenger. The sandbox applies damage on heavy impacts (intensity at least 0.30). The client replays the crash camera effect for passengers and a weaker positional effect for nearby observers.

Both client and server packages can define `onDriverEnter(player, car, seat)` and `onPassengerEnter(player, car, seat)`. Return false to veto an attempt. Seat zero is the driver. The client checks first, then the server checks before granting entry. The sandbox leaves both callbacks unset.

| API | Effect |
| --- | --- |
| `players()`, `name(player)` | Connected IDs and display names |
| `spawn(player, skin, x, y, z [, yaw [, variant]])` | Spawn or revive with full health |
| `createInstance()`, `deleteInstance(world)` | Allocate a world or delete it and its entities. Residents return to world 0, which cannot be deleted. |
| `movePlayer(player, world)`, `instance(id)` | Switch worlds or read membership |
| `vehicle(world, model, x, y, z [, yaw])`, `npc(world, skin, x, y, z [, yaw [, variant]])` | Return a synchronized entity ID, or nil on rejection |
| `swapSkin(id, model, variant)`, `variant(id)` | Set the model and alternate texture flag on a player or NPC, or read the flag |
| `destroy(id)`, `teleport(id, x, y, z [, yaw])` | Remove a non-player entity or move an entity |
| `owner(id)`, `position(id)`, `health(id)` | Owner ID (0 means frozen), x/y/z/yaw, normalized health |
| `stripWeapons(player)`, `equippedWeapon(player)` | Clear inventory or read the last server-granted model. The getter returns nil when unarmed. The sandbox clears inventory on every spawn. The client immediately holsters the held item and cancels pending draws before releasing inventory entries. |
| `equip(player, model)`, `damage(id, amount [, source])` | Grant game equipment or subtract normalized health. Pass a player or vehicle ID from the same instance to trigger impact playback. |
| `send(player, tag, bytes)` | Send within the package. Player 0 broadcasts across worlds. |

Example replacement server script for a private driving area per player:

```lua
local rooms = {}
function onJoin(p)
    local world = createInstance()
    rooms[p] = world
    movePlayer(p, world)
    spawn(p, 0x52, 2454.59, 40.046, -4359.38)
    vehicle(world, 3, 2454.59, 40.046, -4363)
end
function onLeave(p)
    deleteInstance(rooms[p])
    rooms[p] = nil
end
```

### Client Lua

Callbacks are `onInstance(world)`, `onTick(seconds)`, `onFrame(seconds)`, `onPacket(tag, bytes)` and `onHit(target)`. Tags are at most 48 bytes and binary payloads at most 4096 bytes. Use `send(tag, bytes)` to request a server action.

* `onRender(seconds)` runs after `onFrame`. Lua overlays draw on the main back buffer immediately before presentation, so they stay off the minimap. Call `drawText(text, x, y [, size, r, g, b, a, center])` each frame with pixel coordinates, size 8–80 and color channels 0–255. `screenSize()` returns width and height. `worldToScreen(x, y, z)` returns screen x, y and depth or nil.
* `drawRect(x, y, width, height [, r, g, b, a])` fills a rectangle in pixels. Draw calls layer in script order, up to 512 per frame.
* `drawEntityText(text, id, height [, size, r, g, b, a])` centers a label above a player or NPC. Height is the vertical offset in world units. Projection uses the camera at the end of the frame.
* `entityPosition(id)` gives world coordinates. `variant(id)` reports the alternate skin texture.
* `pushInputBlocker()` returns a token. `popInputBlocker([token])` removes that token or the latest blocker owned by this package. `inputBlocked()` checks the whole stack. Only the package with the top blocker can read `textInput()`.
* `playerId()`, `instance()`, `position()` report the local player, world and coordinates.
* `localVehicle(model, x, y, z [, yaw])`, `localNpc(skin, x, y, z [, yaw [, variant]])` and `destroyLocal(id)` manage up to 16 local entities. Changing worlds clears both local and replicated objects.
* `players()` returns a table of player IDs to names in the current instance. `entityModel(id)` and `entityHealth(id)` return nil for absent entities.
* `createMarker(shape, name [, entityId])` returns a local handle. Use `"arrow"` or `"circle"` and a UTF-8 label of up to 64 bytes without a percent sign. The map shows the name when selected. The PC map has 32 shared item slots.
* `attachMarker(handle, id)` follows an entity. `setMarkerPosition(handle, x, y, z [, yaw])` detaches it and sets a fixed point. Use `setMarkerName(handle, name)`, `setMarkerShape(handle, shape)` and `destroyMarker(handle)` to edit and remove markers. Instance changes clear all handles.
* `menuCancelled()` reports pause, focus loss or an unavailable or dead player. `keyPressed(vk)` reports a new press and `keyDown(vk)` reports a held key while the window has focus. Both track Escape, Backspace, Enter, T, Y, Left Shift, arrows and F1–F12. `notify(text)` displays short messages. `setTime(seconds)` accepts values in [0, 86400).

### Synchronization and limitations

The server sends changed entity records and removals on an ordered reliable ENet channel. Each client keeps a per-world scene. A world reset clears it before the next snapshot. Vehicle ownership prefers the driver, then the nearest living player within range who is not riding in that vehicle. Passengers cannot control it. NPCs use proximity. Server revisions invalidate stale inputs on ownership changes, teleports and respawns. Clients simulate owned entities, and the server checks ownership, seat conflicts, instance, movement bounds and health decreases.

Protocol 8 requires matching launcher, client and server builds. Update both sandbox scripts together for the F9 menu. Remote cars, bikes and moving scenery buffer tick snapshots and use the resulting transform for rendering. Locally controlled vehicles retain the game’s own interpolation. Cars and bikes replicate velocity, handling inputs, aggregate damage and up to 20 panel records. Deformation, material, visibility and moving-part transforms travel separately within each record. Unchanged panels reuse the last reliable snapshot.

The player who controls a character reports when a fall starts and when it lands. Observers play the matching idle or moving recovery animation. Entry, carjacking, exit and diving out trigger native animations before seat correction. The server checks proximity and the entry request before transferring an occupied driver seat. The victim reports a native run-over reaction. After proximity and cooldown checks, observers replay the impact without repeating the collision test. Aim pitch, reloads, projectile launches, blasts and vehicle hit locations are replicated. Each projectile has a sequence number. Only its originating client reports the explosion and the server consumes that sequence once. Vehicle destruction and explosive scenery also trigger the server damage callback. Local rendering can differ in decal placement and particle timing.

The server accepts a local recovery jump of up to 1,000 world units once per second when the player lands on foot. This allows water recovery and relies on the client to report a valid destination. The server cannot tell a genuine recovery from a fabricated jump within those limits.

Broken scenery is recorded per instance until deletion or server shutdown. A nearby driver within 25 units gets priority over pedestrians. Outside that area the nearest eligible player within the configured radius (up to 150 units) takes over. When nobody is nearby the server freezes the last pose. Linked fence sections each carry their own body state. For shattered objects without a single body, nearby clients replay the break once. Small fragments use local physics and can land differently. Clients restore broken pieces when a region streams in and reset touched regions when switching instances.

The server tracks up to 1,024 physical props and 32,768 broken scenery records per instance. It replicates the main physical piece’s position, orientation, linear velocity and angular velocity. The game has 20 slots in its physical fragment pool, so busy areas can recycle pieces. Small cosmetic shards and linked secondary fragments can differ between clients.

Player melee uses the paired shove animations. Confirmed hits carry the source for native hit and death reactions. Blood placement uses aim height when available and otherwise defaults to torso height. Each machine simulates animation timing, particles and loose debris locally.

This is a cooperative prototype. The server checks equipment grants, range, instance and cooldown for sandbox hits. It relies on client observations for shots and vehicle motion and cannot independently verify trajectories.

## Integration test

```sh
cmake --preset unix-server-release -DBUILD_TESTING=ON
cmake --build --preset unix-server-release
ctest --test-dir build/unix-server-release --output-on-failure
```

The Python 3 harness starts a real server and two ENet sessions with stand-ins for the game engine. It exercises both Lua runtimes, custom packets, authority, instance transitions, ownership, combat and cleanup. Windows game testing is separate.
