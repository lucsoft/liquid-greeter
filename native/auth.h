#pragma once

#include <gio/gio.h>

/* Returns a displayable error, or NULL after greetd accepts StartSession. */
const char *greeter_login(const char *socket_path, const char *username,
                          const char *secret, gboolean pin, char *const *command);
