#pragma once

#include <epoxy/gl.h>
#include <gio/gio.h>

typedef struct SkwdStream SkwdStream;

SkwdStream *skwd_stream_open(const char *wallpaper, int width, int height);
void skwd_stream_copy_latest(SkwdStream *stream, GLuint texture, int *width, int *height);
void skwd_stream_close(SkwdStream *stream);
