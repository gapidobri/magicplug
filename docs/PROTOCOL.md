# magicplug plugin protocol (api 1)

- **Transport:** Unix domain socket `~/Library/Application Support/magicplug/magicplug.sock`
  (`$MAGICPLUG_SOCKET` overrides on the client side). Mode `0700`. Same-user connections only (checked with `getpeereid`).
- **Framing:** one JSON object per line (`\n`). Max request line 64 KiB.
- **Threading:** requests run on MagicQ's GUI thread, in order per connection.

## Messages
```
request   {"id": <any>, "method": "<name>", "params": {…}}
response  {"id": <same>, "result": {…}}   or   {"id": <same>, "error": {"code": n, "message": "…"}}
event     {"event": "<name>", "data": {…}}
```
`hello` must be the first request.

## Methods
| method | params | result / notes |
|---|---|---|
| `hello` | `plugin` (string), `api` (1) | `{api, magicplug, magicq, native, methods[], events[]}` |
| `ping` | none | `{pong:true}` |
| `log` | `msg` | writes `[plugin] msg` to magicplug.log |
| `programmer.clear` | none | clears the programmer (undoable, same internals as CLEAR / `9H`) |
| `patch.heads` | none | `{heads: [101, 102, …]}`: head numbers (as in Patch) that exist in the loaded show |
| `selection.add` / `selection.remove` | `from`, `to` (head numbers as in Patch, inclusive, ≤4096 per call) | `{matched}`: how many of those heads exist (same internals as `1H`/`2H`) |
| `selection.clear` | none | deselect all (`3H`) |
| `selection.group` | `group` (1..5000) | select group (`4H`) |
| `programmer.intensity` | `level` (0..100 %, whole percent), `fade` (s, optional) | intensity of selected heads (`5H`), via MagicQ's percent table |
| `programmer.attribute` | `attr` (0..63), `value` (0..255), `fade` (s, optional) | raw attribute of selected heads (`6H`). Attribute numbers as in MagicQ's Remote Protocol docs |
| `command` | `cmd` (ChamSys Remote Protocol, ≤900 chars) | error 11 if MagicQ's remote protocol is disabled (MagicQ PC without Wing). `90–94H` and `≥200H` refused (13) |
| `subscribe` / `unsubscribe` | `events` (string[]) | `{events: [current subscriptions]}` |
| `menu.add` | `id`, `title` | adds an item to the magicplug menu (replaces same id). Removed on disconnect |
| `menu.remove` | `id` | none |

Rate limit for every method that changes MagicQ (`command`, `programmer.*`, `selection.*`): 20/s sustained, burst 40 (error 12).

## Events
| event | data | delivery |
|---|---|---|
| `window.front` | `{name}` e.g. `"Patch"`, `"Prog"`, `"Output"` | subscribers |
| `menu.triggered` | `{id}` | always, to the plugin that added the item |

## Error codes
`-32700` invalid JSON · `-32600` invalid request · `-32601` unknown method · `-32602` invalid params ·
`1` hello required · `2` api mismatch · `10` unavailable (binding missing on this MagicQ build) ·
`11` disabled by MagicQ · `12` rate limited · `13` not permitted

## Clients
Go: `go/magicplug` (see `go/plugins/clearbutton`). Manual testing: `nc -U ~/Library/Application\ Support/magicplug/magicplug.sock`.
