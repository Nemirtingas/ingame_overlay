/*
 * Copyright (C) Nemirtingas
 * This file is part of the ingame overlay project
 *
 * The ingame overlay project is free software; you can redistribute it
 * and/or modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 3 of the License, or (at your option) any later version.
 *
 * The ingame overlay project is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with the ingame overlay project; if not, see
 * <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <imgui.h>

namespace InGameOverlay {

// The window hook stops ImGui from accepting events while the application window does not have the focus (WM_KILLFOCUS calls
// ImGuiIO::SetAppAcceptingEvents(false)), and ImGui then drops every Add*Event. Inputs injected by a MCP client do not come from that window:
// they are queued while this object lives, whatever the focus. The previous state comes back at its end.
class McpInjectedInput_t
{
public:
    McpInjectedInput_t() :
        _IO(ImGui::GetIO()),
        _WasAccepting(_IO.AppAcceptingEvents)
    {
        _IO.SetAppAcceptingEvents(true);
    }

    ~McpInjectedInput_t()
    {
        _IO.SetAppAcceptingEvents(_WasAccepting);
    }

    McpInjectedInput_t(McpInjectedInput_t const&) = delete;
    McpInjectedInput_t& operator=(McpInjectedInput_t const&) = delete;

    ImGuiIO& IO() { return _IO; }

private:
    ImGuiIO& _IO;
    bool _WasAccepting;
};

}// namespace InGameOverlay
