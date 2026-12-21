#pragma once

namespace alienorum
{
    // One pass over the composited scene, including custom GPU draws and ImGui.
    class DisplayFilter
    {
        unsigned program = 0, vao = 0, indices = 0, source = 0;
        int width = 0, height = 0;
        void initialize();

        public:
        void apply(int w, int h);
        void restore();
        void release();

        private:
        void draw(bool filtered);
    };
}
