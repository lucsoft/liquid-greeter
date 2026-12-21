#pragma once

#include <gtk/gtk.h>

typedef struct GlassSurface GlassSurface;

GlassSurface *glass_surface_new(GtkLabel *clock, const char *wallpaper_path);
GtkWidget *glass_surface_widget(GlassSurface *surface);
void glass_surface_update(GlassSurface *surface, GtkWidget *shape, gboolean field,
                          gboolean focused, float opacity, float target_y_offset, gboolean animated);
void glass_surface_free(GlassSurface *surface);
