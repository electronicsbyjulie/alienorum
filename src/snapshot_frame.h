#pragma once

#include <string>
#include <SDL.h>
#include <SDL_opengl.h>

#include "display_filter.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"

extern bool redlight_mode;

namespace alienorum
{
    std::string snapshot_basename();

    inline bool draw_snapshot_scene(bool, bool, bool splash)
    {
        return !splash;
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

    class SceneFramebuffer
    {
        PFNGLGENFRAMEBUFFERSPROC generate = nullptr;
        PFNGLDELETEFRAMEBUFFERSPROC erase = nullptr;
        PFNGLBINDFRAMEBUFFERPROC bind = nullptr;
        PFNGLFRAMEBUFFERTEXTURE2DPROC attach = nullptr;
        PFNGLCHECKFRAMEBUFFERSTATUSPROC status = nullptr;
        PFNGLBLITFRAMEBUFFERPROC blit = nullptr;
        DisplayFilter filter;
        GLuint framebuffer = 0, color = 0;
        int width = 0, height = 0;

        public:
        bool prepare(int w, int h)
        {
            if (w <= 0 || h <= 0) return false;
            if (w == width && h == height) return framebuffer != 0;
            if (!generate)
            {
                generate = reinterpret_cast<PFNGLGENFRAMEBUFFERSPROC>(SDL_GL_GetProcAddress("glGenFramebuffers"));
                erase = reinterpret_cast<PFNGLDELETEFRAMEBUFFERSPROC>(SDL_GL_GetProcAddress("glDeleteFramebuffers"));
                bind = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(SDL_GL_GetProcAddress("glBindFramebuffer"));
                attach = reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DPROC>(SDL_GL_GetProcAddress("glFramebufferTexture2D"));
                status = reinterpret_cast<PFNGLCHECKFRAMEBUFFERSTATUSPROC>(SDL_GL_GetProcAddress("glCheckFramebufferStatus"));
                blit = reinterpret_cast<PFNGLBLITFRAMEBUFFERPROC>(SDL_GL_GetProcAddress("glBlitFramebuffer"));
            }
            if (!generate || !erase || !bind || !attach || !status || !blit) return false;

            width = w;
            height = h;
            if (!framebuffer) generate(1, &framebuffer);
            if (!color) glGenTextures(1, &color);
            GLint previous_texture, previous_draw;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous_draw);
            glBindTexture(GL_TEXTURE_2D, color);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            bind(GL_DRAW_FRAMEBUFFER, framebuffer);
            attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
            const bool complete = status(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            bind(GL_DRAW_FRAMEBUFFER, previous_draw);
            glBindTexture(GL_TEXTURE_2D, previous_texture);
            if (!complete) release();
            return complete;
        }

        void release()
        {
            filter.release();
            if (framebuffer) erase(1, &framebuffer);
            if (color) glDeleteTextures(1, &color);
            framebuffer = color = 0;
        }

        template<class Capture>
        void present(ImDrawData& frame, const ImDrawList* scene, int offset, bool clean_capture, Capture capture)
        {
            const int w = int(frame.DisplaySize.x * frame.FramebufferScale.x);
            const int h = int(frame.DisplaySize.y * frame.FramebufferScale.y);
            const bool filtered = redlight_mode && w > 0 && h > 0;
            const bool clean = clean_capture && scene;
            present_layers(frame, scene, offset, clean, [&]()
            {
                if (filtered) filter.apply(w, h);
                capture();
                // A clean snapshot precedes the overlays. Composite them on the
                // original scene so no filtered pixel is ever used as input.
                if (filtered && clean) filter.restore();
            });
            if (filtered && clean) filter.apply(w, h);
        }

        private:
        template<class Capture>
        void present_layers(ImDrawData& frame, const ImDrawList* scene, int offset, bool clean_capture, Capture capture)
        {
            if (!offset || !framebuffer || !frame.CmdListsCount || frame.CmdLists[0] != scene)
            {
                render_snapshot_frame(frame, clean_capture ? scene : nullptr, capture);
                return;
            }

            GLint previous_draw, previous_read;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous_draw);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous_read);
            const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
            glDisable(GL_SCISSOR_TEST);
            bind(GL_FRAMEBUFFER, framebuffer);
            glClear(GL_COLOR_BUFFER_BIT);
            render_snapshot_layer(frame, 0, 1);
            if (clean_capture) capture();

            bind(GL_DRAW_FRAMEBUFFER, previous_draw);
            bind(GL_READ_FRAMEBUFFER, framebuffer);
            // Both rectangles use OpenGL's bottom-left origin. Crop the bottom rows.
            if (offset < height)
            {
                blit(0, offset, width, height, 0, 0, width, height - offset, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
            bind(GL_READ_FRAMEBUFFER, previous_read);
            if (scissor) glEnable(GL_SCISSOR_TEST);
            render_snapshot_layer(frame, 1, frame.CmdListsCount);
            if (!clean_capture) capture();
        }
    };
}
