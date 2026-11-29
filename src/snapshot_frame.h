#pragma once

#include "imgui.h"
#include "imgui_impl_opengl3.h"

namespace alienorum
{
    inline bool draw_snapshot_scene(bool menu_clicked, bool snapshot_requested, bool splash)
    {
        return !splash && (!menu_clicked || snapshot_requested);
    }

    inline void render_snapshot_layer(const ImDrawData& frame, int first, int end)
    {
        if (first == end) return;
        ImDrawData layer;
        layer.Valid = frame.Valid;
        layer.DisplayPos = frame.DisplayPos;
        layer.DisplaySize = frame.DisplaySize;
        layer.FramebufferScale = frame.FramebufferScale;
        layer.OwnerViewport = frame.OwnerViewport;
        layer.Textures = frame.Textures;
        for (int i = first; i < end; ++i)
        {
            layer.AddDrawList(frame.CmdLists[i]);
        }
        ImGui_ImplOpenGL3_RenderDrawData(&layer);
    }

    template<class Capture>
    void render_snapshot_frame(ImDrawData& frame, const ImDrawList* scene, Capture capture)
    {
        if (scene)
        {
            const int scene_lists = frame.CmdListsCount && frame.CmdLists[0] == scene ? 1 : 0;
            render_snapshot_layer(frame, 0, scene_lists);
            capture();
            render_snapshot_layer(frame, scene_lists, frame.CmdListsCount);
        }
        else
        {
            ImGui_ImplOpenGL3_RenderDrawData(&frame);
            capture();
        }
    }
}
