#include "s3e_layout.h"
#include <string>
namespace eka2l1::drivers {
    void export_benchmark_audio(const std::string &, std::uint64_t);
}
// Independent desktop fixed-function reference for the N-Gage EGL imports.
#define GL_GLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using U = std::uint32_t;
namespace {
    void insist(bool v, int id) {
        if (!v) {
            std::fprintf(stderr, "NATIVEGL check %d (%x)\n", id, eglGetError());
            std::fflush(nullptr);
            std::_Exit(121);
        }
    }
    float fx(U x) { return static_cast<int32_t>(x) / 65536.0f; }
    struct Attribute {
        U size = 0, type = 0, stride = 0, ptr = 0;
        bool enabled = false;
        std::vector<unsigned char> contents;
    };
    struct Fixed {
        EGLDisplay dp = EGL_NO_DISPLAY;
        EGLContext ctx = EGL_NO_CONTEXT;
        EGLSurface surf = EGL_NO_SURFACE;
        Attribute vert, color, tex[2], normal;
        U client = 0, active = 0, names = 0, frame = 0, draws = 0, total = 0, err = 0;
        int align = 4;
        std::vector<unsigned char> ebo, texture;
        std::array<unsigned char, 320 * 240 * 4> pixels;
        FILE *seq = nullptr;
        U finish = s3e::stop_us;
        U pixelsAt = 0;
        static constexpr U interval = 100000;
        void start() {
            if (dp != EGL_NO_DISPLAY)
                return;
            dp = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
            int ma, mi;
            insist(eglInitialize(dp, &ma, &mi), 1);
            EGLConfig opts[256];
            int count = 0;
            EGLint attrib[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 5, EGL_GREEN_SIZE, 6, EGL_BLUE_SIZE, 5, EGL_DEPTH_SIZE, 16, EGL_NONE };
            insist(eglChooseConfig(dp, attrib, opts, 256, &count) && count > 0, 2);
            EGLConfig cfg = opts[0];
            int best = INT32_MAX;
            for (int i = 0; i < count; i++) {
                auto get = [&](int k) {int x=0;eglGetConfigAttrib(dp,opts[i],k,&x);return x; };
                int score = get(EGL_BUFFER_SIZE) + get(EGL_DEPTH_SIZE) + get(EGL_SAMPLES) * 100;
                if (score < best) {
                    best = score;
                    cfg = opts[i];
                }
            }
            insist(eglBindAPI(EGL_OPENGL_API), 3);
            EGLint s[] = { EGL_WIDTH, 320, EGL_HEIGHT, 240, EGL_NONE };
            surf = eglCreatePbufferSurface(dp, cfg, s);
            ctx = eglCreateContext(dp, cfg, EGL_NO_CONTEXT, nullptr);
            insist(eglMakeCurrent(dp, surf, surf, ctx), 4);
            int depth, green;
            glGetIntegerv(GL_DEPTH_BITS, &depth);
            glGetIntegerv(GL_GREEN_BITS, &green);
            std::fprintf(stderr, "NATIVEGL %s %s G%d D%d\n", glGetString(GL_RENDERER), glGetString(GL_VERSION), green, depth);
            insist(depth == 16 && green == 6, 22);
            glLightModeli(GL_LIGHT_MODEL_LOCAL_VIEWER, GL_FALSE);
            glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_FALSE);
            glViewport(0, 0, 320, 240);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            seq = std::fopen("/work/native-gl.tsv", "wb");
            insist(seq, 5);
        }
        void swap(U us, uint64_t slots) {
            frame++;
            int save = 0;
            auto error = glGetError();
            if (error && err++ < 20)
                std::fprintf(stderr, "NATIVEGL err %x at %u draws=%u\n", error, frame, draws);
            if (us >= pixelsAt) {
                char path[80];
                snprintf(path, sizeof(path), "/work/fixed/gl-%05u.rgba", frame);
                glReadPixels(0, 0, 320, 240, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                auto f = std::fopen(path, "wb");
                insist(f, 6);
                insist(std::fwrite(pixels.data(), 1, pixels.size(), f) == pixels.size() && !std::fclose(f), 23);
                save = 1;
                pixelsAt = interval ? (us / interval + 1) * interval : us;
            }
            std::fprintf(seq, "%u\t%u\t%llu\t%u\t%u\t%u\t%u\t%d\n", frame, us, (unsigned long long)slots, draws, total, 0u, err, save);
            std::fflush(seq);
            if (us >= finish) {
                eka2l1::drivers::export_benchmark_audio("/work/frames", us);
                std::fprintf(stderr, "NATIVEGL complete %u %u %u %u\n", us, frame, draws, err);
                std::fflush(nullptr);
                std::_Exit(err ? 123 : 0);
            }
        }
    };
    Fixed gl;
    using Read = void (*)(void *, U, void *, U);
    using Write = void (*)(void *, U, U);
    struct Call {
        void *cpu;
        Read read;
        Write write;
        U *r;
        U word(U a) {
            U x;
            read(cpu, a, &x, 4);
            return x;
        }
        U arg(U k) { return k < 4 ? r[k] : word(r[13] + 4 * (k - 4)); }
        const void *copy(std::vector<unsigned char> &v, U addr, U bytes) {
            insist(bytes < 16 * 1024 * 1024 && addr && addr + bytes >= addr, 7);
            v.resize(bytes);
            read(cpu, addr, v.data(), bytes);
            return v.data();
        }
        void attr(Attribute &a, U count, U k) {
            if (!a.enabled)
                return;
            U width = (a.type == GL_UNSIGNED_BYTE || a.type == GL_BYTE) ? 1 : 2;
            insist(a.type == GL_BYTE || a.type == GL_UNSIGNED_BYTE || a.type == GL_SHORT, 8);
            insist(a.ptr && a.size <= 4 && a.size >= 2 && a.stride <= 1024 && count <= 65536 && count, 9);
            U stride = a.stride ? a.stride : a.size * width;
            auto p = copy(a.contents, a.ptr, (count - 1) * stride + a.size * width);
            switch (k) {
            case 0:
                glVertexPointer(a.size, a.type, a.stride, p);
                break;
            case 1:
                glColorPointer(a.size, a.type, a.stride, p);
                break;
            case 2:
                glNormalPointer(a.type, a.stride, p);
                break;
            default:
                glClientActiveTexture(GL_TEXTURE0 + k - 3);
                glTexCoordPointer(a.size, a.type, a.stride, p);
                break;
            }
        }
        void draw(bool indexed, U a, U b, U c, U d) {
            U count = indexed ? b : c;
            if (!count)
                return;
            insist(count <= 65536 && (indexed || b <= 65536 - count), 10);
            U num = b + c;
            if (indexed) {
                insist(c == GL_UNSIGNED_SHORT || c == GL_UNSIGNED_BYTE, 11);
                U size = c == GL_UNSIGNED_SHORT ? 2 : 1;
                copy(gl.ebo, d, count * size);
                num = 0;
                for (U i = 0; i < count; i++) {
                    U index = 0;
                    std::memcpy(&index, gl.ebo.data() + i * size, size);
                    num = std::max(index + 1, num);
                }
            }
            attr(gl.vert, num, 0);
            attr(gl.color, num, 1);
            attr(gl.normal, num, 2);
            attr(gl.tex[0], num, 3);
            attr(gl.tex[1], num, 4);
            glClientActiveTexture(GL_TEXTURE0 + gl.client);
            if (indexed)
                glDrawElements(a, count, c, gl.ebo.data());
            else
                glDrawArrays(a, b, count);
            gl.draws++;
        }
        Attribute &array(U a) {
            if (a == GL_VERTEX_ARRAY)
                return gl.vert;
            if (a == GL_COLOR_ARRAY)
                return gl.color;
            if (a == GL_NORMAL_ARRAY)
                return gl.normal;
            insist(a == GL_TEXTURE_COORD_ARRAY, 12);
            return gl.tex[gl.client];
        }
        void bind(Attribute &a, U size, U type, U stride, U addr) {
            a.size = size;
            a.type = type;
            a.stride = stride;
            a.ptr = addr;
        }
        void texture(U a, U b, U c, U d) {
            U w = d, h = arg(4), border = arg(5), fmt = arg(6), type = arg(7), address = arg(8);
            insist(w && h && w <= 2048 && h <= 2048 && border == 0, 13);
            insist((fmt == GL_RGB || fmt == GL_RGBA || fmt == GL_ALPHA || fmt == GL_LUMINANCE || fmt == GL_LUMINANCE_ALPHA)
                    && (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1),
                24);
            U size = type == GL_UNSIGNED_BYTE ? (fmt == GL_RGB ? 3 : 4) : 2;
            U bytes = (h - 1) * ((w * size + gl.align - 1) & -gl.align) + w * size;
            auto p = address ? copy(gl.texture, address, bytes) : nullptr;
            glTexImage2D(a, b, c, w, h, border, fmt, type, p);
        }
        void vec(U addr, float *v, int n = 4) {
            for (int i = 0; i < n; i++)
                v[i] = fx(word(addr + 4 * i));
        }
        U execute(U key, U us, uint64_t inst);
    };
}
extern "C" unsigned fixed_command(U pc, U *regs, void *cpu, Read rd, Write wr, U us, uint64_t inst) {
    Call call{ cpu, rd, wr, regs };
    return call.execute(pc, us, inst);
}

namespace {
    U Call::execute(U key, U us, uint64_t inst) {
        auto a = r[0], b = r[1], c = r[2], d = r[3];
        float v[16];
        switch (key) {
        case s3e::s3eConfigGetString:
            if (a != s3e::section || (b != s3e::raster && b != s3e::transform && b != s3e::lighting))
                return 0;
            write(cpu, c, (word(c) & 0xff000000) | 0x5748u);
            r[0] = 0;
            return 1;
        case s3e::s3eGLGetInt:
            r[0] = a ? 0 : 0x110;
            return 1;
        case s3e::s3eGLGetNativeWindow:
            r[0] = 1;
            return 1;
        case s3e::eglGetDisplay:
            r[0] = 1;
            return 1;
        case s3e::eglInitialize:
            if (b)
                write(cpu, b, 1);
            if (c)
                write(cpu, c, 1);
            r[0] = 1;
            return 1;
        case s3e::eglGetConfigs:
            if (b && c)
                write(cpu, b, 1);
            write(cpu, d, 1);
            r[0] = 1;
            return 1;
        case s3e::eglChooseConfig:
            if (c && d)
                write(cpu, c, 1);
            write(cpu, arg(4), 1);
            r[0] = 1;
            return 1;
        case s3e::eglGetConfigAttrib: {
            int val = 0;
            switch (c) {
            case EGL_BUFFER_SIZE:
            case EGL_DEPTH_SIZE:
                val = 16;
                break;
            case EGL_RED_SIZE:
            case EGL_BLUE_SIZE:
                val = 5;
                break;
            case EGL_GREEN_SIZE:
                val = 6;
                break;
            case EGL_CONFIG_CAVEAT:
                val = EGL_NONE;
                break;
            case EGL_CONFIG_ID:
            case EGL_RENDERABLE_TYPE:
                val = 1;
                break;
            case EGL_SURFACE_TYPE:
                val = EGL_WINDOW_BIT;
                break;
            }
            write(cpu, d, val);
            r[0] = 1;
            return 1;
        }
        case s3e::eglQueryString:
            r[0] = s3e::empty;
            return 1;
        case s3e::eglGetProcAddress:
            r[0] = 0;
            return 1;
        case s3e::eglCreateWindowSurface:
        case s3e::eglCreateContext:
        case s3e::eglMakeCurrent:
        case s3e::eglDestroyContext:
        case s3e::eglDestroySurface:
        case s3e::eglTerminate:
            gl.start();
            r[0] = 1;
            return 1;
        case s3e::eglSwapBuffers:
            gl.swap(us, inst);
            r[0] = 1;
            return 1;
        case s3e::glGetString:
            r[0] = a == GL_RENDERER ? s3e::renderer : s3e::empty;
            return 1;
        case s3e::glGetIntegerv: {
            int x = 0;
            switch (a) {
            case GL_MAX_TEXTURE_SIZE:
                x = 2048;
                break;
            case GL_MAX_TEXTURE_UNITS:
                x = 2;
                break;
            case GL_DEPTH_BITS:
                x = 16;
                break;
            case GL_MAX_LIGHTS:
                x = 8;
                break;
            case GL_RED_BITS:
            case GL_BLUE_BITS:
                x = 5;
                break;
            case GL_GREEN_BITS:
            case GL_MAX_CLIP_PLANES:
                x = 6;
                break;
            }
            write(cpu, b, x);
            r[0] = 0;
            return 1;
        }
        case s3e::glGenTextures:
            insist(a < 32768, 15);
            for (U i = 0; i < a; i++)
                write(cpu, b + i * 4, ++gl.names);
            r[0] = 0;
            return 1;
        case s3e::glEnable:
            glEnable(a);
            break;
        case s3e::glDisable:
            glDisable(a);
            break;
        case s3e::glActiveTexture:
            insist(a == GL_TEXTURE0 || a == GL_TEXTURE1, 16);
            gl.active = a - GL_TEXTURE0;
            glActiveTexture(a);
            break;
        case s3e::glClientActiveTexture:
            insist(a == GL_TEXTURE0 || a == GL_TEXTURE1, 17);
            gl.client = a - GL_TEXTURE0;
            glClientActiveTexture(a);
            break;
        case s3e::glEnableClientState:
            array(a).enabled = true;
            glEnableClientState(a);
            break;
        case s3e::glDisableClientState:
            array(a).enabled = false;
            glDisableClientState(a);
            break;
        case s3e::glVertexPointer:
            bind(gl.vert, a, b, c, d);
            break;
        case s3e::glColorPointer:
            bind(gl.color, a, b, c, d);
            break;
        case s3e::glNormalPointer:
            bind(gl.normal, 3, a, b, c);
            break;
        case s3e::glTexCoordPointer:
            bind(gl.tex[gl.client], a, b, c, d);
            break;
        case s3e::glDrawArrays:
            draw(false, a, b, c, d);
            break;
        case s3e::glDrawElements:
            draw(true, a, b, c, d);
            break;
        case s3e::glTexEnvx:
            glTexEnvi(a, b, c);
            break;
        case s3e::glTexParameterx:
            glTexParameteri(a, b, c);
            break;
        case s3e::glBindTexture:
            glBindTexture(a, b);
            break;
        case s3e::glDeleteTextures:
            insist(a < 32768, 18);
            for (U i = 0; i < a; i++) {
                U name = word(b + 4 * i);
                glDeleteTextures(1, &name);
            }
            break;
        case s3e::glTexImage2D:
            texture(a, b, c, d);
            break;
        case s3e::glPixelStorei:
            if (a == GL_UNPACK_ALIGNMENT) {
                insist(b == 1 || b == 2 || b == 4 || b == 8, 25);
                gl.align = b;
            }
            glPixelStorei(a, b);
            break;
        case s3e::glMatrixMode:
            glMatrixMode(a);
            break;
        case s3e::glLoadIdentity:
            glLoadIdentity();
            break;
        case s3e::glLoadMatrixx:
            vec(a, v, 16);
            glLoadMatrixf(v);
            break;
        case s3e::glMultMatrixx:
            vec(a, v, 16);
            glMultMatrixf(v);
            break;
        case s3e::glTranslatex:
            glTranslatef(fx(a), fx(b), fx(c));
            break;
        case s3e::glRotatex:
            glRotatef(fx(a), fx(b), fx(c), fx(d));
            break;
        case s3e::glScalex:
            glScalef(fx(a), fx(b), fx(c));
            break;
        case s3e::glOrthox:
            glOrtho(fx(a), fx(b), fx(c), fx(d), fx(arg(4)), fx(arg(5)));
            break;
        case s3e::glFrustumx:
            glFrustum(fx(a), fx(b), fx(c), fx(d), fx(arg(4)), fx(arg(5)));
            break;
        case s3e::glPushMatrix:
            glPushMatrix();
            break;
        case s3e::glPopMatrix:
            glPopMatrix();
            break;
        case s3e::glViewport:
            glViewport(a, b, c, d);
            break;
        case s3e::glScissor:
            glScissor(a, b, c, d);
            break;
        case s3e::glFogx:
            if (a == GL_FOG_MODE)
                glFogi(a, b);
            else
                glFogf(a, fx(b));
            break;
        case s3e::glFogxv:
            vec(b, v);
            glFogfv(a, v);
            break;
        case s3e::glLightxv:
            vec(c, v);
            glLightfv(a, b, v);
            break;
        case s3e::glMaterialxv:
            vec(c, v, b == GL_SHININESS ? 1 : 4);
            glMaterialfv(a, b, v);
            break;
        case s3e::glLightModelx:
            glLightModeli(a, b);
            break;
        case s3e::glLightModelxv:
            vec(b, v);
            glLightModelfv(a, v);
            break;
        case s3e::glShadeModel:
            glShadeModel(a);
            break;
        case s3e::glClear:
            glClear(a);
            break;
        case s3e::glClearColorx:
            glClearColor(fx(a), fx(b), fx(c), fx(d));
            break;
        case s3e::glColor4x:
            glColor4f(fx(a), fx(b), fx(c), fx(d));
            break;
        case s3e::glDepthRangex:
            glDepthRange(fx(a), fx(b));
            break;
        case s3e::glAlphaFuncx:
            glAlphaFunc(a, fx(b));
            break;
        case s3e::glDepthMask:
            glDepthMask(a);
            break;
        case s3e::glDepthFunc:
            glDepthFunc(a);
            break;
        case s3e::glBlendFunc:
            glBlendFunc(a, b);
            break;
        case s3e::glCullFace:
            glCullFace(a);
            break;
        case s3e::glHint:
            glHint(a, b);
            break;
        case s3e::glFrontFace:
            glFrontFace(a);
            break;
        case s3e::glColorMask:
            glColorMask(a, b, c, d);
            break;
        default:
            return 0;
        }
        r[0] = 0;
        gl.total++;
        return 1;
    }
}
