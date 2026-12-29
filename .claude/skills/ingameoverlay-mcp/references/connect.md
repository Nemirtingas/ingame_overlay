# Connecting a client to an overlay

## The server exists only when built and started

- Build InGameOverlay with `-DINGAMEOVERLAY_BUILD_MCP=ON` (default: the value of `INGAMEOVERLAY_BUILD_TESTS`). It also builds and installs
  `ingame_overlay_mcp_bridge`. `-DINGAMEOVERLAY_MCP_IMGUI_INSPECTOR=OFF` removes the `imgui_*` tools only.
- The application starts it explicitly: `RendererHook_t::StartMcpServer(name, callbacks)`; nothing listens otherwise. Its
  `McpServerCallbacks_t` give `overlay_set_visible` and the `overlay_visible` field of `overlay_status`.
- The test overlay `overlay_example` starts it when `INGAMEOVERLAY_MCP` is set, with the name in `INGAMEOVERLAY_MCP_NAME`:

  ```sh
  INGAMEOVERLAY_MCP=1 ./linux_opengl_app liboverlay_example.so
  ```

  Other applications have their own switch: read their documentation.

## Endpoints

One endpoint per process and per name, restricted to the current user: a named pipe on Windows, a Unix socket on Linux, a bootstrap
service on macOS. A name is up to 32 letters, digits, `-` or `_`; empty is the default endpoint. Several overlays of one process each have
their own name (`overlay_status` reports it).

A server takes **one client at a time**: a second bridge can't use the overlay until the first one ends. On Windows it fails with
`No overlay is listening...` although `--list` shows the overlay.

An application can instead carry the messages itself (`StartMcpServerWithTransport`): then connect through its protocol, not the bridge.

## The bridge

MCP clients launch stdio servers; `ingame_overlay_mcp_bridge` forwards stdio to an endpoint.

| Option | Effect |
| --- | --- |
| (none) | the only running overlay |
| `--name <name>` | the overlay with that endpoint name (`--name ""`: the one without a name) |
| `--pid <pid>` | the overlay of that process (always needed on macOS, which cannot list endpoints) |
| `--wait <seconds>` | wait for the endpoint to appear (it does once the renderer is detected) |
| `--list` | print the running overlays, one `<pid> [<name>]` per line, and exit |

Register it in the MCP client as a stdio server, for example:

```json
{ "mcpServers": { "ingame-overlay": { "command": "<bin>/ingame_overlay_mcp_bridge", "args": ["--name", "<name>", "--wait", "30"] } } }
```

or `claude mcp add ingame-overlay -- <bin>/ingame_overlay_mcp_bridge --wait 30` with Claude Code. Through `ssh <host> <bridge> ...` the
bridge reaches an overlay on another machine.

## Checks

- `ingame_overlay_mcp_bridge --list` shows nothing: the application did not start the server, is not built with MCP, or runs as another
  user.
- `No overlay is listening` but `--list` shows the overlay: another client is connected, or `--name` / `--pid` don't match.
- Connected but tools fail with `The application doesn't render any frame.`: bring the application to the front or wait for it to render.
- `overlay_status` with `hook_state` other than `Ready`: `Unknown` before the first hooked frame, `Reset` or `Removing` while the renderer
  is reset or removed; wait, then check again.
