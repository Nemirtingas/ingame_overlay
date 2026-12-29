---
name: ingameoverlay-mcp
description: Inspect and drive the Dear ImGui overlay of a running application through InGameOverlay's MCP server - overlay_* tools (status, screenshot, input, visibility), imgui_* tools (window and item trees, clicks, values, text) and application-registered tools. Use to test or check an injected overlay, reproduce an overlay bug, or connect a client to it. Not for C++ changes of the hooks.
metadata:
  version: "1"
---

# Driving an InGameOverlay overlay through MCP

An application that uses InGameOverlay may start its MCP server (`RendererHook_t::StartMcpServer`). A client reaches it through
`ingame_overlay_mcp_bridge`, a stdio MCP server forwarding to the overlay's endpoint. A built-in tool returns one text holding a single
JSON document (an object, or an array for `overlay_windows`); a screenshot also returns a PNG image. Errors are plain text.

| File | Read it for |
| --- | --- |
| [references/tools.md](references/tools.md) | every tool: arguments, results, errors |
| [references/connect.md](references/connect.md) | building the server, starting it, registering the bridge, several overlays, remote machines |

## 1. Connect

No `overlay_*` tool listed: the client is not connected. Follow [references/connect.md](references/connect.md); in short, register
`ingame_overlay_mcp_bridge --wait 30` (`--name <name>` / `--pid <pid>` when several overlays run, `--list` to see them) as a stdio MCP server.
Then `overlay_status`: `hook_state: "Ready"` and `frame_running: true` mean the overlay renders (`Unknown`: no frame hooked yet, wait). Tools that need a frame fail with
`The application doesn't render any frame.` while the application is minimized, paused or loading.

The tool list changes while connected (the application adds and removes its own tools): list the tools again when one is missing.
`imgui_*` tools are absent when the server was built without the inspector.

## 2. Look

1. `overlay_screenshot` to see the frame (`include_overlay: false`: the application alone).
2. `overlay_windows` for the ImGui windows, `imgui_tree {"window": ...}` for their items (type, `id`, label, value, rect, state),
   `imgui_find {"query": ...}` to search by label or text.
3. `imgui_state` when input or focus behaves oddly; `imgui_debug_log` to trace ImGui's own decisions.

## 3. Act, then check

- Prefer `imgui_item` (by `id` from `imgui_tree` / `imgui_find`, or `label` + `window`): it returns the item before and after the action,
  and its mouse actions scroll the item into view and bring its window to front. Actions: `click`, `double_click`, `right_click`, `hover`, `activate`, `focus`,
  `scroll_to`, `check` / `uncheck`, `open` / `close`, `set_value`, `set_text`, `info`.
- A combo option: `click` the combo, then `click` the option in the popup that opened.
- `imgui_window` moves, resizes, scrolls, collapses, focuses or closes a window.
- Raw input when no item fits: `overlay_mouse`, `overlay_key`, `overlay_text`, in display pixels (`overlay_status` gives the display
  size; a screenshot is scaled down: multiply its coordinates by `source_width / width`).
- A success only means that the action was sent: compare `after` (a window with `NoMove` ignores `move`, without any error).
- After any action: `overlay_wait_frames {"count": 3}`, then read again (`imgui_item info`, `imgui_tree`, a screenshot).

Injected input reaches ImGui only: the application never sees it and its window hook is not exercised; say so when it matters. Items
scrolled out of a list clipper are not submitted: scroll first. The real user's input is governed by `overlay_input_policy`. No tool
reads the current policy: change it only when needed, and tell the user what you set.

## 4. Report

State what you observed (results, screenshots) and what you could not check (application input path, other platforms, clipped items).
