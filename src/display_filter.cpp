#include "display_filter.h"
#include <SDL.h>
#include <stdexcept>
#include <string>
#include "imgui/backends/imgui_impl_opengl3_loader.h"

namespace alienorum
{
    static GLuint filter_shader(GLenum type, const char* body)
    {
#if defined(IMGUI_IMPL_OPENGL_ES3)
        const char* version = "#version 300 es\nprecision highp float;\n";
#elif defined(__APPLE__)
        const char* version = "#version 150\n";
#else
        const char* version = "#version 130\n";
#endif
        const char* parts[] = {version, body};
        GLuint shader = glCreateShader(type);
        glShaderSource(shader, 2, parts, nullptr);
        glCompileShader(shader);
        GLint ok = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            char log[1024] = {};
            glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
            glDeleteShader(shader);
            throw std::runtime_error(std::string("Display filter shader failed. ") + log);
        }
        return shader;
    }

    void DisplayFilter::initialize()
    {
        const GLuint vertex = filter_shader(GL_VERTEX_SHADER, R"GLSL(
void main()
{
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    gl_Position = vec4(corner * 4.0 - 1.0, 0.0, 1.0);
}
)GLSL");
        const GLuint fragment = filter_shader(GL_FRAGMENT_SHADER, R"GLSL(
uniform sampler2D sourceImage;
uniform bool filtered;
out vec4 pixel;
void main()
{
    pixel = texelFetch(sourceImage, ivec2(gl_FragCoord.xy), 0);
    if (filtered)
    {
        pixel.r = min(1.0, pixel.r + 0.5 * pixel.g + 0.3 * pixel.b);
        pixel.gb /= 3.0;
    }
}
)GLSL");
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        GLint ok = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) throw std::runtime_error("Display filter link failed");
        glGenTextures(1, &source);
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &indices);
        GLint previous = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous);
        glBindVertexArray(vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
        const unsigned short triangle[] = {0, 1, 2};
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(triangle), triangle, GL_STREAM_DRAW);
        glBindVertexArray(previous);
    }

    void DisplayFilter::apply(int w, int h)
    {
        if (!program) initialize();
        using Copy = void (APIENTRY *)(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
        static const auto copy = reinterpret_cast<Copy>(SDL_GL_GetProcAddress("glCopyTexSubImage2D"));
        if (!copy) throw std::runtime_error("Framebuffer copy unavailable");
        GLint texture;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glBindTexture(GL_TEXTURE_2D, source);
        if (width != w || height != h)
        {
            width = w;
            height = h;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        copy(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
        glBindTexture(GL_TEXTURE_2D, texture);
        draw(true);
    }

    void DisplayFilter::restore()
    {
        draw(false);
    }

    void DisplayFilter::draw(bool filtered)
    {
        GLint old_program, old_vao, old_texture, old_unit, viewport[4];
        glGetIntegerv(GL_VIEWPORT, viewport);
        glViewport(0, 0, width, height);
        glGetIntegerv(GL_CURRENT_PROGRAM, &old_program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &old_vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &old_unit);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
        constexpr GLenum states[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST, GL_CULL_FACE};
        GLboolean enabled[sizeof(states) / sizeof(states[0])];
        int i = 0;
        for (auto state : states)
        {
            enabled[i++] = glIsEnabled(state);
            glDisable(state);
        }
        glUseProgram(program);
        glBindTexture(GL_TEXTURE_2D, source);
        glUniform1i(glGetUniformLocation(program, "filtered"), filtered);
        glBindVertexArray(vao);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr);
        glBindVertexArray(old_vao);
        glUseProgram(old_program);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glBindTexture(GL_TEXTURE_2D, old_texture);
        glActiveTexture(old_unit);
        i = 0;
        for (auto state : states) if (enabled[i++]) glEnable(state);
    }

    void DisplayFilter::release()
    {
        if (source) glDeleteTextures(1, &source);
        if (indices) glDeleteBuffers(1, &indices);
        if (vao) glDeleteVertexArrays(1, &vao);
        if (program) glDeleteProgram(program);
        *this = DisplayFilter();
    }
}
