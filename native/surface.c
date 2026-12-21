#include "surface.h"
#include <epoxy/gl.h>
#include "skwd.h"
#include <math.h>

struct GlassSurface {
    GtkWidget *area;
    GtkLabel *clock;
    GLuint program, vao, vbo, wallpaper, digits;
    int video_width, video_height;
    char *clock_text;
    int clock_width, clock_height;
    SkwdStream *stream;
    char *wallpaper_path;
    int viewport_width, viewport_height;
    gint64 viewport_changed;
    gboolean stream_started;
    float geometry[5], from[5], material, from_material, opacity, focus_light, target_y_offset;
    gint64 transition_start;
    GtkWidget *shape;
    gboolean field;
};

static GLuint shader(GLenum type, const char *file, const char *prefix) {
    g_autofree char *code = NULL;
    if (!g_file_get_contents(file, &code, NULL, NULL)) return 0;
    GLuint result = glCreateShader(type);
    const char *parts[] = {prefix, code};
    glShaderSource(result, 2, parts, NULL);
    glCompileShader(result);
    GLint ok;
    glGetShaderiv(result, GL_COMPILE_STATUS, &ok);
    if (ok) return result;
    char log[2048];
    glGetShaderInfoLog(result, sizeof(log), NULL, log);
    g_warning("Glass shader: %s", log);
    glDeleteShader(result);
    return 0;
}

static GLuint make_texture(int unit) {
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

static void realized(GtkGLArea *area, GlassSurface *surface) {
    gtk_gl_area_make_current(area);
    if (gtk_gl_area_get_error(area)) return;

    GLuint vert = shader(GL_VERTEX_SHADER, GREETER_DATA "/glass.vert",
                         "#version 330 core\n#define attribute in\n");
    GLuint frag = shader(GL_FRAGMENT_SHADER, GREETER_DATA "/glass.frag",
                         "#version 330 core\nout vec4 colorOut;\n"
                         "#define texture2D texture\n#define gl_FragColor colorOut\n");
    if (!vert || !frag) {
        if (vert) glDeleteShader(vert);
        if (frag) glDeleteShader(frag);
        return;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vert);
    glAttachShader(program, frag);
    glLinkProgram(program);
    glDeleteShader(vert);
    glDeleteShader(frag);
    GLint ok;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(program);
        return;
    }

    surface->program = program;
    glUseProgram(program);
    glGenVertexArrays(1, &surface->vao);
    glBindVertexArray(surface->vao);
    glGenBuffers(1, &surface->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, surface->vbo);
    const float vertices[] = {-1,-1, 1,-1, -1,1, 1,1};
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    GLint position = glGetAttribLocation(program, "position");
    glEnableVertexAttribArray(position);
    glVertexAttribPointer(position, 2, GL_FLOAT, GL_FALSE, 0, NULL);

    surface->wallpaper = make_texture(0);
    g_autoptr(GdkPixbuf) fallback = gdk_pixbuf_new_from_file(GREETER_DATA "/fallback.png", NULL);
    if (fallback) {
        int w = gdk_pixbuf_get_width(fallback), h = gdk_pixbuf_get_height(fallback);
        int channels = gdk_pixbuf_get_n_channels(fallback);
        int stride = gdk_pixbuf_get_rowstride(fallback);
        const guchar *pixels = gdk_pixbuf_read_pixels(fallback);
        GLenum format = channels == 4 ? GL_RGBA : GL_RGB;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, format, GL_UNSIGNED_BYTE, NULL);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int y = 0; y < h; y++)
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, 1, format, GL_UNSIGNED_BYTE, pixels + y * stride);
        surface->video_width = w;
        surface->video_height = h;
    } else {
        const guint8 pixel[] = {17, 17, 17, 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        surface->video_width = surface->video_height = 1;
    }
    surface->digits = make_texture(1);
    glUniform1i(glGetUniformLocation(program, "wallpaper"), 0);
    glUniform1i(glGetUniformLocation(program, "digits"), 1);
    gtk_widget_set_opacity(GTK_WIDGET(surface->clock), 0);
}

static void unrealized(GtkGLArea *area, GlassSurface *surface) {
    gtk_gl_area_make_current(area);
    if (!surface->program || gtk_gl_area_get_error(area)) return;
    skwd_stream_close(g_steal_pointer(&surface->stream));
    surface->stream_started = FALSE;
    glDeleteTextures(1, &surface->wallpaper);
    glDeleteTextures(1, &surface->digits);
    glDeleteBuffers(1, &surface->vbo);
    glDeleteVertexArrays(1, &surface->vao);
    glDeleteProgram(surface->program);
    surface->program = 0;
    g_clear_pointer(&surface->clock_text, g_free);
}

static void upload_clock(GlassSurface *surface, int scale) {
    const char *text = gtk_label_get_text(surface->clock);
    int w = gtk_widget_get_width(GTK_WIDGET(surface->clock)) * scale + 16 * scale;
    int h = gtk_widget_get_height(GTK_WIDGET(surface->clock)) * scale;
    if (w <= 16 * scale || h <= 0 ||
        (w == surface->clock_width && h == surface->clock_height &&
         g_strcmp0(text, surface->clock_text) == 0)) return;

    PangoLayout *layout = gtk_label_get_layout(surface->clock);
    PangoRectangle ink;
    pango_layout_get_pixel_extents(layout, &ink, NULL);
    cairo_surface_t *mask = cairo_image_surface_create(CAIRO_FORMAT_A8, w, h);
    cairo_t *cr = cairo_create(mask);
    cairo_scale(cr, scale, scale);
    cairo_translate(cr, 8 - ink.x, (h / scale - ink.height) / 2.0 - ink.y);
    cairo_set_source_rgba(cr, 1, 1, 1, 1);
    pango_cairo_show_layout(cr, layout);
    cairo_destroy(cr);
    cairo_surface_flush(mask);

    const unsigned char *alpha = cairo_image_surface_get_data(mask);
    int stride = cairo_image_surface_get_stride(mask);
    g_autofree guint8 *rg = g_malloc_n(w * h, 2);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            unsigned sum = 0;
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++)
                    sum += alpha[CLAMP(y + dy * scale, 0, h - 1) * stride +
                                 CLAMP(x + dx * scale, 0, w - 1)];
            rg[(y*w+x)*2] = sum / 25;
            rg[(y*w+x)*2+1] = alpha[y * stride + x];
        }
    }
    cairo_surface_destroy(mask);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, surface->digits);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, w, h, 0, GL_RG, GL_UNSIGNED_BYTE, rg);
    g_free(surface->clock_text);
    surface->clock_text = g_strdup(text);
    surface->clock_width = w;
    surface->clock_height = h;
}

static gboolean render(GtkGLArea *area, GdkGLContext *context G_GNUC_UNUSED,
                       GlassSurface *surface) {
    if (!surface->program) return TRUE;
    int scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
    float w = gtk_widget_get_width(GTK_WIDGET(area)) * scale;
    float h = gtk_widget_get_height(GTK_WIDGET(area)) * scale;
    glViewport(0, 0, w, h);
    glUseProgram(surface->program);
    gint64 now = g_get_monotonic_time();
    if (surface->viewport_width != w || surface->viewport_height != h) {
        surface->viewport_width = w;
        surface->viewport_height = h;
        surface->viewport_changed = now;
        surface->stream_started = FALSE;
    }
    if (!surface->stream_started && w > 0 && h > 0 &&
        now - surface->viewport_changed >= 150 * G_TIME_SPAN_MILLISECOND) {
        skwd_stream_close(g_steal_pointer(&surface->stream));
        surface->stream_started = TRUE;
        surface->stream = skwd_stream_open(surface->wallpaper_path, w, h);
    }
    skwd_stream_copy_latest(surface->stream, surface->wallpaper, &surface->video_width, &surface->video_height);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, surface->wallpaper);
    upload_clock(surface, scale);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, surface->digits);
    float ratio = (w / h) / ((float)surface->video_width / surface->video_height);
#define UNIFORM(name) glGetUniformLocation(surface->program, name)
    glUniform2f(UNIFORM("viewport"), w, h);
    glUniform2f(UNIFORM("crop"), MIN(1, ratio), MIN(1, 1 / ratio));
    glUniform1f(UNIFORM("pixelScale"), scale);

    graphene_rect_t clock;
    if (surface->clock_text &&
        gtk_widget_compute_bounds(GTK_WIDGET(surface->clock), surface->area, &clock)) {
        glUniform4f(UNIFORM("clockBounds"), (clock.origin.x - 8) * scale,
                    clock.origin.y * scale, surface->clock_width, surface->clock_height);
    }

    graphene_rect_t bounds;
    if (surface->shape && gtk_widget_compute_bounds(surface->shape, surface->area, &bounds)) {
        float target[] = { bounds.origin.x, bounds.origin.y + surface->target_y_offset, bounds.size.width,
                           bounds.size.height, surface->field ? bounds.size.height / 2 : 30 };
        float t = MIN(1., (g_get_monotonic_time() - surface->transition_start) / 390000.);
        float remaining = powf(1 - t, 3);
        for (int i = 0; i < 5; i++)
            surface->geometry[i] = target[i] + (surface->from[i] - target[i]) * remaining;
        surface->material = surface->field + (surface->from_material - surface->field) * remaining;
        float *g = surface->geometry;
        glUniform4f(UNIFORM("glass"), g[0]*scale, g[1]*scale, g[2]*scale, g[3]*scale);
        glUniform1f(UNIFORM("radius"), MAX(1, g[4]*scale));
        glUniform1f(UNIFORM("fieldMaterial"), surface->material);
        glUniform1f(UNIFORM("glassOpacity"), surface->opacity);
        glUniform1f(UNIFORM("fieldFocus"), surface->focus_light);
    }
#undef UNIFORM
    glBindVertexArray(surface->vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    return TRUE;
}

GlassSurface *glass_surface_new(GtkLabel *clock, const char *wallpaper_path) {
    GlassSurface *surface = g_new0(GlassSurface, 1);
    surface->clock = clock;
    surface->wallpaper_path = g_strdup(wallpaper_path);
    surface->area = g_object_ref_sink(gtk_gl_area_new());
    gtk_gl_area_set_allowed_apis(GTK_GL_AREA(surface->area), GDK_GL_API_GL);
    gtk_gl_area_set_required_version(GTK_GL_AREA(surface->area), 3, 3);
    gtk_gl_area_set_auto_render(GTK_GL_AREA(surface->area), FALSE);
    gtk_widget_set_hexpand(surface->area, TRUE);
    gtk_widget_set_vexpand(surface->area, TRUE);
    g_signal_connect(surface->area, "realize", G_CALLBACK(realized), surface);
    g_signal_connect(surface->area, "unrealize", G_CALLBACK(unrealized), surface);
    g_signal_connect(surface->area, "render", G_CALLBACK(render), surface);
    return surface;
}

GtkWidget *glass_surface_widget(GlassSurface *surface) { return surface->area; }

void glass_surface_update(GlassSurface *surface, GtkWidget *shape, gboolean field,
                          gboolean focused, float opacity, float target_y_offset, gboolean animated) {
    if (shape != surface->shape) {
        memcpy(surface->from, surface->geometry, sizeof(surface->from));
        surface->from_material = surface->material;
        surface->transition_start = animated && surface->opacity > 0.02 ? g_get_monotonic_time() : 0;
        surface->shape = shape;
        surface->field = field;
    }
    surface->opacity = opacity;
    surface->target_y_offset = target_y_offset;
    surface->focus_light += ((float)focused - surface->focus_light) * (animated ? 0.22f : 1);
    gtk_gl_area_queue_render(GTK_GL_AREA(surface->area));
}

void glass_surface_free(GlassSurface *surface) {
    if (gtk_widget_get_realized(surface->area)) unrealized(GTK_GL_AREA(surface->area), surface);
    g_signal_handlers_disconnect_by_data(surface->area, surface);
    g_object_unref(surface->area);
    g_free(surface->clock_text);
    g_free(surface->wallpaper_path);
    g_free(surface);
}
