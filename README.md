# dpwebsp: LAN play for DirectPlay games, made for Heroes of Might and Magic II

HoMM2's network game still works on modern Windows through its TCP/IP
option, but that needs every guest to know and type the host's IP address.
The game's other option, IPX through DirectPlay, found games by itself: guests
saw the games on the network and picked one. Windows no longer has an IPX
provider, so that option fails.

dpwebsp brings that convenience back over a normal network: guests search,
see the games that answer, and join one, with no IP address needed. (Typing
an address still works, e.g. for a host on another network.) It has three
parts:

- **`dpwebsp.dll`**: a DirectPlay *service provider*, the plug-in DirectPlay
  uses for one kind of connection. It carries the game over your LAN: guests
  find games by UDP broadcast (as IPX games did) or by the host's address,
  then connect to the host by TCP.
- **`dplayx.dll` (dpproxy)**: a stand-in for DirectPlay in the game folder.
  It forwards every call to Windows' own DirectPlay, logs it, and adds the
  HoMM2 features: the in-game connection list, the list of games to join,
  and a clean exit when the host leaves.
- **`dptest.exe`**: a test tool, to check the provider without the game.

The provider is listed as **"Internet Lobby (WebSocket) for DirectPlay"**,
after the planned next stage (an Internet lobby). At present it plays over the
local network, or with any host whose address you can reach.

## Build

Open `dpwebsp.slnx` (VS 2022 17.13+) or `dpwebsp.sln` and build **x86** (Debug
or Release). DirectPlay is 32-bit only. The output goes to `bin\Debug` or
`bin\Release`:

| File | What it is |
|---|---|
| `dpwebsp.dll` | the service provider |
| `dpwebsp.ini` | settings for both DLLs (copied from `resource\`) |
| `dplayx.dll`, `dplay.dll` | dpproxy, the same file under both names |
| `dptest.exe` | the test tool |
| `dpwsockx.dll` | a copy of `dpwebsp.dll`, only for `dptest ... ipx` (see below); not needed in the game folder |

### Without Visual Studio (GCC)

The `Makefile` builds the same files with GCC (MinGW-w64), into `bin\gcc`.
On Windows, use the **x86** edition of
[w64devkit](https://github.com/skeeto/w64devkit), a free, portable GCC kit:
unpack it, then in this folder run

```
<w64devkit>in\make.exe
```

From Linux, with the i686 MinGW-w64 cross compiler: `make CROSS=i686-w64-mingw32-`.
`homm2-modern`'s `build.ps1` downloads w64devkit and builds every component
this way.

Both compilers build the same code. Where the HoMM2 code guards a call into
the game against crashes (`src/seh.h`), MSVC uses `__try`/`__except` and GCC
a vectored exception handler.

## Install (on every PC)

1. Turn on DirectPlay if it isn't already: *Control Panel > Programs > Turn
   Windows features on or off > Legacy Components > DirectPlay*.
2. Copy `dpwebsp.dll`, `dpwebsp.ini`, `dplayx.dll` and `dplay.dll` into the
   HoMM2 folder (e.g. `C:\GOG Games\HoMM 2 Gold`). The registry stores the
   provider's full path, so don't move `dpwebsp.dll` afterwards.
3. Register the provider from an **administrator** command prompt:

   ```
   C:\Windows\SysWOW64\regsvr32.exe "C:\GOG Games\HoMM 2 Gold\dpwebsp.dll"
   ```

   This adds "Internet Lobby (WebSocket) for DirectPlay" to DirectPlay's list
   of connections (in the 32-bit registry view, where DirectPlay looks).
   `regsvr32 /u` with the same path removes it again. `tools\register.reg` /
   `tools\unregister.reg` do the same by hand (edit the path inside first).

That's all HoMM2 needs: dpproxy shows the new entry in the game. Every PC
must use the same `Port` in `dpwebsp.ini` (default 47650).

To undo everything, run the `regsvr32 /u` command and delete the four files.

## Playing HoMM2

- **Multi-Player > Network** shows the game's own scrolling list (the one
  Load Game uses), titled **"Connect with:"**, with the installed DirectPlay
  connections. Pick **Internet Lobby (WebSocket)** and press OKAY, then
  choose Host or Guest as usual. CANCEL goes back to the Multi-Player menu.
  The last connection used is selected next time.
- **Host:** dpwebsp listens on port 47650 (UDP for searches, TCP for the
  game). Windows Firewall may ask the first time: allow it. Only the host
  needs this; guests need no open ports. `dpwebsp.log` lists the addresses
  guests can type.
- **Guest:** the game's own text box asks for the server: type the host's IP
  or name (optionally `:port`), or `LAN` to search the local network. It
  remembers what you typed.
- **Choosing a game:** the games that answer are listed in the game's list,
  titled "Join a game:", e.g. `Player (DESKTOP-1) - 1 of 6 players -
  192.168.1.20`: the host's player name and PC name, the players, and the
  address. Pick one with OKAY. CANCEL keeps "Waiting On Host"; the list comes
  back when another game answers.
- **If the host leaves** or the connection to it is lost, the guest's game
  says so in its own message box and closes, a few seconds later. HoMM2 on
  its own would wait forever.

Other entries in "Connect with:":

- **TCP-IP (Heroes II)** is the game's original TCP/IP button. It is not
  DirectPlay but the game's own network code, with its own IP prompt, and it
  only connects to players who chose the same entry.
- **Internet TCP-IP Connection (DirectPlay)** is Windows' DirectPlay TCP/IP
  provider, a different protocol from both of the above.
- **IPX Connection** only appears if you installed the IPX entry (below).

Everyone must pick the same kind of connection.

### How it works

- A guest finds games by UDP: a broadcast for `LAN`, or straight to the
  address typed.
- Each guest keeps one TCP connection to the host. The host relays
  guest-to-guest messages, routing them by DirectPlay player id.
- HoMM2 uses the provider's GUID as its DirectPlay application GUID, and
  DirectPlay only answers searches from the same application. dpproxy always
  hands DirectPlay the standard IPX GUID instead, so PCs that picked different
  entries for this provider (its own entry, or the IPX entry below) still see
  each other.
- HoMM2 names every session alike ("Heroes2 - Players 1-6"). So the host adds
  its player and PC name to its answer to a search, and the guest removes it
  again before DirectPlay sees it. A host with an older `dpwebsp.dll` is
  listed by session name instead.

## Settings (`dpwebsp.ini`)

`[dpwebsp]`, read by the provider:

| Key | Default | Meaning |
|---|---|---|
| `Port` | 47650 | host port, UDP and TCP; the same on every PC |
| `InGameDialog` | 1 | HoMM2: ask for the server in the game's own text box. 0, another game, or an unknown HoMM2 build: a "Join a network game" window instead (empty = search the LAN) |
| `JoinDialog` | 1 | 0 = don't ask at all; search `JoinAddress` |
| `JoinAddress` | empty | address to search when `JoinDialog = 0`, and the window's starting value; empty = the local network |
| `LastJoin` | | the last address typed (written by dpwebsp) |
| `GameList` | 1 | HoMM2: list the games found to choose from. 0 = join the first that answers |
| `GameListAlways` | 1 | 1 = list even a single game; 0 = join a single game without asking |
| `GameListWait` | 1500 | ms to collect answers before listing them |
| `HoldPlayerDelete` | 15000 | ms before telling the game that a guest who quit was deleted, so HoMM2 doesn't also ask "has been timed out ... computer player?" |
| `IpxMode` | lobby | when loaded as the IPX provider: `lobby` = this provider; `passthrough` = forward to `RealProvider` (an IPX-capable provider, e.g. IPXWrapper's) and log |
| `RealProvider` | empty | path of that provider |
| `Popup` | 0 | 1 = message box when the provider starts |
| `HexBytes` | 64 | bytes of each message to hex-dump into the log |
| `HeaderSize` | 16 | bytes DirectPlay reserves for the provider; leave it |

`[HoMM2]`, read by dpproxy:

| Key | Default | Meaning |
|---|---|---|
| `SkipNetworkMenu` | 1 | Network goes straight to "Connect with:". 0 = the game's IPX / TCP/IP / NETBIOS menu |
| `ProviderPicker` | 1 | with `SkipNetworkMenu = 0`: the IPX button asks which DirectPlay connection to use, one at a time in a YES/NO box (NO = next). 0 = it uses the IPX entry, as the game always did |
| `PickerHide` | empty | connections to leave out of "Connect with:" and the YES/NO picker, as comma-separated parts of their names, e.g. `Serial,Modem` |
| `LastProvider` | | the last connection chosen (written by dpproxy) |

## Optional: the IPX entry

Without dpproxy, HoMM2 (and other games with a fixed IPX option) only look
for a provider named "IPX". You can add one that points at dpwebsp. From an
**administrator** prompt:

```
C:\Windows\SysWOW64\regsvr32.exe /n /i:ipx "C:\GOG Games\HoMM 2 Gold\dpwebsp.dll"
```

This creates "IPX Connection For DirectPlay" with the standard IPX GUID. If
an IPX entry already exists (for example from IPXWrapper), it redirects that
entry and saves its original path. `/u /n /i:ipx` with the same path undoes
either; `tools\ipx.reg` / `tools\ipx-remove.reg` are the manual version.

With dpproxy as well, the same DLL would appear twice; "Connect with:" then
lists it once, as "IPX Connection". Playing works with either entry, and PCs
with and without the IPX entry can play together.

## Logs

- `dpwebsp.log` (next to `dpwebsp.dll`): what the provider does: searches,
  the games found, connections, and every message sent.
- `dpproxy.log` (in the game folder): every DirectPlay call the game makes,
  with its arguments and result, plus the HoMM2 features' decisions.

Both keep growing (each run is appended); delete them whenever you like. Look
here first when two PCs don't see each other: the host's `dpwebsp.log` should
show the guest's search arriving.

## Test without the game

From `bin\Debug` (or wherever `dptest.exe` and the DLLs are):

| Command | What it does |
|---|---|
| `dptest` | lists DirectPlay's connections, ours marked `->` |
| `dptest load` | creates a DirectPlay object on dpwebsp: `SPInit` in `dpwebsp.log` |
| `dptest enum` | searches for sessions for 1 second |
| `dptest host` | hosts a session until you press Enter |
| `dptest join` | searches, joins the first session found, stays until Enter |

Add `ipx` to use the IPX entry instead, e.g. `dptest enum ipx`.

For a two-window test, set `JoinDialog = 0` in the `dpwebsp.ini` next to
`dptest.exe`, run `dptest host` in one console and `dptest join` in another,
on one PC or two. The join should print `session: dptest session` and
`Open(DPOPEN_JOIN) -> 0x00000000`, and the host's `dpwebsp.log` should show
`guest ... connected as client 2`. `bin\Debug` also holds dpproxy, so dptest
there runs through it too; that's harmless.

## Limitations

- The HoMM2 features only apply to the GOG `HEROES2W.EXE`: dpproxy and the
  list check the game's code before using it, and otherwise leave the game
  as it was.
- Other DirectPlay games can use the provider if they show DirectPlay's list
  of connections, or through the IPX entry.
- No Internet lobby yet: to play over the Internet, the host's port 47650
  (UDP and TCP) must be reachable, and guests type the host's address.

## License and game files

dpwebsp, dpproxy and dptest are MIT-licensed (see `LICENSE`). `src/dpsp.h`
declares the DirectPlay service-provider interface from its documented
layouts (cross-checked against Wine's headers; no Wine code is included).

This project contains no files, art or code from Heroes of Might and Magic II.
The HoMM2 features call into the GOG `HEROES2W.EXE` you own at known
addresses, for interoperability, and check its code before doing so. You
need your own copy of the game. Heroes of Might and Magic is a trademark of
its owner; this project is not affiliated with or endorsed by them.
