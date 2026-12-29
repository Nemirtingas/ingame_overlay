# The MCP tools of InGameOverlay

A result is one text holding a single JSON document. Errors come back as plain text with the tool error flag.
Arguments are a JSON object; the schemas declare no other member, but the server ignores an unknown one: a misspelled argument is silent. Coordinates are ImGui display pixels, origin at the top left.

## `overlay_*` tools

| Tool | Arguments | Result |
| --- | --- | --- |
| `overlay_status` | | `pid`, `name` (endpoint), `renderer`, `library`, `hook_started`, `hook_state` (`Ready`, `Reset`, `Removing`, `Unknown`), `frame_count`, `frame_running`; while frames run: `display_width`, `display_height`, `framerate`, `backend_renderer`, `backend_platform`, `want_capture_mouse`, `want_capture_keyboard`, `overlay_visible` (if the application reports it) |
| `overlay_wait_frames` | `count` (1-10000, default 1), `timeout_ms` (1-60000, default 5000) | `frame_count` reached; `Timeout: N of M frames rendered.` otherwise |
| `overlay_windows` | | an array with one object per ImGui window: `name`, `x`, `y`, `width`, `height`, `active` (submitted last frame), `focused` |
| `overlay_screenshot` | `include_overlay` (default true; false: before the overlay is drawn), `max_dimension` (16-8192, default 1024) | a PNG image and an object `width`, `height`, `source_width`, `source_height` |
| `overlay_mouse` | `x`, `y` (required), `action` (`move` default, `click`, `down`, `up`), `button` (0 left, 1 right, 2 middle, 3-4) | `queued: true`; ImGui trickles queued events, so a click spans a few frames |
| `overlay_key` | `key` (an ImGui key name: `A`, `Enter`, `Tab`, `Escape`, `LeftCtrl`, `F1`...), `action` (`press` default, `down`, `up`) | `queued: true`; `Unknown key: ...` otherwise. Hold a modifier with `down`, press the key, then `up` |
| `overlay_text` | `text` (UTF-8) | `queued: true`; typed into the focused ImGui text input |
| `overlay_input_policy` | `hide_from_app`, `hide_from_overlay` (booleans, each optional) | `applied: true`; who receives the **real** user input. Omitted members stay unchanged; the current policy can't be read |
| `overlay_set_visible` | `visible` | `applied: true`; `This application doesn't support it.` when the application gave no callback |

## `imgui_*` tools (inspector built in)

Each call captures one frame. Item ids are `"0x..."` strings, valid while the item keeps its ImGui id.

| Tool | Arguments | Result |
| --- | --- | --- |
| `imgui_tree` | `window` (name, with or without its `##` suffix), `include_clipped`, `include_inactive`, `include_decorations` (all default false) | `frame` and `windows`, back to front, with `child_windows` and `items` as trees (nested items in `children`); an item has `type`, `id` (none for texts), `label`, `value`, `text`, `data_type`, `min`, `max`, `rect` [x, y, width, height], `state` (checked, open, selected, writable, disabled, hovered, active, focused, clipped) |
| `imgui_find` | `query` (case insensitive substring of label or text), `type` (e.g. `Button`), `window`, `limit` (1-1000, default 50) | `frame`, `count` (all the matches), `truncated` (more than `limit`) and `items`, each with its `window` and `path` (window decorations only when searched by `type`) |
| `imgui_item` | `id`, or `label` (+ `window` when ambiguous); `action` (default `click`); `value` (number or bool, `set_value`), `clamp` (default true), `text` (`set_text`), `submit` (default true: Enter after `set_text`, ignored by multiline inputs) | `action`, `item` (before), `after` (`null` if the item is gone), `written` (the value `set_value` wrote), `note`; only `item` for `info` |
| `imgui_window` | `name` (required), `action` (`info` default, `focus`, `collapse`, `expand`, `move` with `x` `y`, `resize` with `width` `height`, `scroll` to offset `x` and / or `y`, `close` (only a window with a close button; the application decides what happens)) | `action`, `window` (before) and `after`; only `window` for `info` |
| `imgui_state` | | mouse, keys down, hovered / focused / active window and item, nav item, open popups, edited text input, drag and drop, metrics |
| `imgui_debug_log` | `enable`, `disable` (arrays of categories: `error`, `activeid`, `focus`, `popup`, `nav`, `clipper`, `selection`, `io`, `font`, `inputrouting`, `table`), `clear`, `max_bytes` (256-1048576, default 16384) | `enabled` categories, `skipped_errors`, `truncated`, `log` (its end) |

Item types: `Button`, `Checkbox`, `RadioButton`, `Slider`, `Drag`, `InputText`, `InputScalar`, `Combo`, `TreeNode`, `CollapsingHeader`,
`TabItem`, `Menu`, `MenuItem`, `Selectable`, `ColorButton`, `Text`, less common ones (`VSlider`, `InputTextMultiline`, `ArrowButton`,
`ImageButton`, `TextLink`, `PlotLines`...) and decorations (`TitleBar`, `CloseButton`...). A widget without the
fork's value hooks still appears, without its type and value.

`imgui_item` actions:

| Action | Does |
| --- | --- |
| `click`, `double_click`, `right_click`, `hover` | move the mouse on the item (scrolled into view, window brought to front) |
| `activate`, `focus`, `scroll_to` | press like the keyboard would / give it focus / scroll it into view |
| `check`, `uncheck`, `open`, `close` | activate only when the state differs |
| `set_value` | writes a number or bool in a `Slider`, `Drag`, `InputScalar`, `Checkbox`; the application sees a normal edit |
| `set_text` | replaces the content of a text input (also `Slider` / `Drag` / `InputScalar` through their text mode) |
| `info` | returns the item only |

Common errors and what to do:

| Error | Do |
| --- | --- |
| `No item 0x... in the last frame` | the window is closed or collapsed, or the item is clipped: open, expand or scroll, then search again |
| `Several items are labelled ...` / `Several windows are named ...` | use the listed id or full name, or add `window` |
| `The item is disabled` / `isn't checkable` / `can't be opened` | the item does not support it: read its `state` |
| `No screenshot received` / `Unsupported screenshot format` | the renderer hook did not deliver a usable image: report it, use the `imgui_*` tools |
| `The value of this item can't be written` | use `set_text` or clicks |
| `The ImGui context has changed during the capture, try again.` | call again (the renderer was reset) |

## Application tools

Any other tool in the list was registered by the application (`RendererHook_t::AddMcpTool`): its name, description and input schema are
the application's. It runs on the render thread before the overlay is drawn, so it needs frames too: without any, the error has no text. It may appear or disappear while
connected: list the tools again. OverlayUI hosts publish their `ui_*` tools this way (skill `overlayui-design` of OverlayUI).
