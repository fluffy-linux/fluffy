/* mesa-core's smoke test draws with this: one frame, a green triangle on
 * red, without a display (EGL's surfaceless platform), read back.  It
 * prints the renderer's name; its status is 1 if the picture is wrong. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>

static const char *vertex =
    "attribute vec2 at; void main() { gl_Position = vec4(at, 0.0, 1.0); }";
static const char *fragment =
    "void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }";

static void
shader(GLuint program, GLenum type, const char *source)
{
    GLuint s = glCreateShader(type);

    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    glAttachShader(program, s);
}

int
main(void)
{
    static const GLfloat corners[] = { -1, -1, 1, -1, -1, 1 };
    static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    EGLContext context;
    GLuint program, framebuffer, picture;
    GLubyte in[4] = { 0 }, out[4] = { 0 };

    if (!eglInitialize(display, NULL, NULL)
        || !(context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, version))
        || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
        fprintf(stderr, "no OpenGL without a display: EGL error 0x%x\n", eglGetError());
        return 1;
    }
    glGenRenderbuffers(1, &picture);
    glBindRenderbuffer(GL_RENDERBUFFER, picture);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGB565, 64, 64);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, picture);
    glViewport(0, 0, 64, 64);

    program = glCreateProgram();
    shader(program, GL_VERTEX_SHADER, vertex);
    shader(program, GL_FRAGMENT_SHADER, fragment);
    glBindAttribLocation(program, 0, "at");
    glLinkProgram(program);
    glUseProgram(program);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
    glEnableVertexAttribArray(0);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, in);
    glReadPixels(56, 56, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);

    printf("%s\n", glGetString(GL_RENDERER));
    return !(in[0] == 0 && in[1] == 255 && out[0] == 255 && out[1] == 0);
}
