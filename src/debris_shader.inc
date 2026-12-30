// Set to 1 for 16 midpoint samples at half resolution on each axis.
// At 0 use the full-resolution column length of an equivalent uniform belt.
#ifndef DEBRIS_16_SAMPLES
#define DEBRIS_16_SAMPLES 0
#endif

static const char* debris_vertex = R"GLSL(#version 130
uniform mat4 belt;
uniform int pass;
out vec2 uv;
void main()
{
    uv = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec2 xy = pass == 1 ? 2.0*uv-1.0 : mix(belt[3].xy, belt[3].zw, uv);
    gl_Position = vec4(xy, 0.0, 1.0);
}
)GLSL";

static const char* debris_fragment = "#version 130\n"
#if DEBRIS_16_SAMPLES
    "#define SAMPLED\n"
#endif
R"GLSL(
in vec2 uv;
out vec4 color;
uniform sampler2D image;
uniform int pass;
uniform mat4 belt;
uniform float focal;
vec3 ray, closest, pole;
float h, sigma;

// Mild forward scattering (Henyey-Greenstein g = 0.35) and inverse square illumination.
float scatter(float t)
{
    vec3 p = closest + t*ray;
    float d2 = max(dot(p,p), .01);
    float phase = 1.1225 + .7*dot(p,ray)*inversesqrt(d2);
    float flux = .8775 / (d2*phase*sqrt(phase));
#ifdef SAMPLED
    float z = dot(p,pole);
    // REASONS Eq. 1. Scale height grows with cylindrical radius at fixed H/r.
    float r = max(.1,length(p-z*pole));
    vec2 u = vec2((r-1.0)/sigma, z/(h*r));
    flux *= exp(-.5*dot(u,u))/r;
#endif
    return flux;
}

float column()
{
    vec3 c = belt[0].xyz;
    pole = belt[1].xyz;
    sigma = belt[0].w;
    h = belt[1].w;
    vec2 xy = mix(belt[3].xy, belt[3].zw, uv);
    ray = normalize(vec3(xy.x, xy.y*belt[2].w, focal));
    closest = cross(ray, cross(ray,c));
#ifdef SAMPLED
    const float extent = 3.0;
#else
    // Same integrated mass as a unit-peak Gaussian along each axis.
    const float extent = 1.253314;
#endif
    float outerR = 1.0 + extent*sigma;
    float innerR = max(.10, 1.0 - extent*sigma);
    float height = extent*h;
#ifdef SAMPLED
    height *= outerR;
#endif
    float limit = length(vec2(outerR,height));
    float lo = max(-limit,-dot(c,ray)), hi = limit;
    float z = dot(closest,pole), dz = dot(ray,pole);
    if (abs(dz) < 1e-7)
    {
        if (abs(z) > height) return 0.0;
    }
    else
    {
        lo = max(lo, -z/dz-height/abs(dz));
        hi = min(hi, -z/dz+height/abs(dz));
    }
    if (hi <= lo) return 0.0;

    // Intersect the outer cylinder and subtract the inner cavity. Distances
    // are relative to closest approach so a distant thin belt retains precision.
    vec3 p = closest-z*pole, v = ray-dz*pole;
    float a = dot(v,v);
    float split = .5*(lo+hi), gap = 0.0;
    if (a < 1e-12)
    {
        if (length(p) < innerR || length(p) > outerR) return 0.0;
    }
    else
    {
        split = -dot(p,v)/a;
        vec3 nearAxis = p+split*v;
        float r2 = dot(nearAxis,nearAxis);
        if (r2 >= outerR*outerR) return 0.0;
        float span = sqrt((outerR*outerR-r2)/a);
        lo = max(lo, split-span);
        hi = min(hi, split+span);
        gap = sqrt(max(0.0,(innerR*innerR-r2)/a));
    }
    float front = max(0.0, min(hi,split-gap)-lo);
    float back = max(0.0, hi-max(lo,split+gap));
    float len = front+back;
    if (len <= 0.0) return 0.0;
#ifdef SAMPLED
    float sum = 0.0;
    for (int i=0; i<16; ++i)
    {
        float t = len*(float(i)+.5)/16.0;
        sum += scatter(t < front ? lo+t : hi-len+t);
    }
    return sum*len/16.0;
#else
    return front*scatter(lo+.5*front) + back*scatter(hi-.5*back);
#endif
}

void main()
{
#ifdef SAMPLED
    if (pass == 2)
    {
        color = texture(image,uv);
        return;
    }
#endif
    float density = column() / (2.506628*belt[1].w);
    color = vec4(1.0-exp(-belt[2].rgb*density),0.0);
}
)GLSL";

static void render_debris(const ImDrawList*, const ImDrawCmd* command)
{
    const auto& draw = *static_cast<const DebrisDraw*>(command->UserCallbackData);
    static SDL_GLContext context = nullptr;
    static GLuint program = 0, vao = 0, indices = 0;
    static const auto uniformFloat = reinterpret_cast<void (APIENTRY *)(GLint, GLfloat)>(
        SDL_GL_GetProcAddress("glUniform1f"));
    if (!uniformFloat) return;
#if DEBRIS_16_SAMPLES
    static GLuint fbo = 0, texture = 0;
    static int width = 0, height = 0;
    static const auto generate = reinterpret_cast<void (APIENTRY *)(GLsizei, GLuint*)>(
        SDL_GL_GetProcAddress("glGenFramebuffers"));
    static const auto bind = reinterpret_cast<void (APIENTRY *)(GLenum, GLuint)>(
        SDL_GL_GetProcAddress("glBindFramebuffer"));
    static const auto attach = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, GLenum, GLuint, GLint)>(
        SDL_GL_GetProcAddress("glFramebufferTexture2D"));
    static const auto status = reinterpret_cast<GLenum (APIENTRY *)(GLenum)>(
        SDL_GL_GetProcAddress("glCheckFramebufferStatus"));
    if (!generate || !bind || !attach || !status) return;
    constexpr GLenum target = 0x8CA9; // GL_DRAW_FRAMEBUFFER
#endif
    if (context != SDL_GL_GetCurrentContext())
    {
        context = SDL_GL_GetCurrentContext();
        program = vao = indices = 0;
#if DEBRIS_16_SAMPLES
        fbo = texture = width = height = 0;
#endif
    }
    if (!program)
    {
        GLuint vs = compile_shader(GL_VERTEX_SHADER, debris_vertex);
        GLuint fs = compile_shader(GL_FRAGMENT_SHADER, debris_fragment);
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &indices);
        glBindVertexArray(vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
        const unsigned short order[] = {0, 1, 2, 2, 1, 3};
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(order), order, GL_STREAM_DRAW);
#if DEBRIS_16_SAMPLES
        generate(1, &fbo);
        glGenTextures(1, &texture);
#endif
    }
    glUseProgram(program);
    glBindVertexArray(vao);
    glUniformMatrix4fv(glGetUniformLocation(program, "belt"), 1, GL_FALSE, draw.parameters.data());
    uniformFloat(glGetUniformLocation(program, "focal"), draw.zoom);
#if DEBRIS_16_SAMPLES
    GLint viewport[4], previous;
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(0x8CA6, &previous); // GL_DRAW_FRAMEBUFFER_BINDING
    const auto& b = draw.parameters;
    int w = std::max(1, int(ceil(viewport[2]*(b[14]-b[12])*.25)));
    int h = std::max(1, int(ceil(viewport[3]*(b[15]-b[13])*.25)));
    glActiveTexture(GL_TEXTURE0);
    if (w != width || h != height)
    {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        width = w;
        height = h;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    bind(target, fbo);
    attach(target, 0x8CE0, GL_TEXTURE_2D, texture, 0); // GL_COLOR_ATTACHMENT0
    if (status(target) != 0x8CD5)
    {
        bind(target, previous);
        return;
    }
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    GLint pass = glGetUniformLocation(program, "pass");
    glUniform1i(pass, 1);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
    bind(target, previous);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(pass, 2);
#endif
    glBlendFuncSeparate(GL_ONE, GL_ONE, 0, GL_ONE);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
}

void queue_debris(const DebrisDraw& draw)
{
    auto* list = ImGui::GetBackgroundDrawList();
    DebrisDraw copy = draw;
    list->AddCallback(render_debris, &copy, sizeof(copy));
    list->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
}
