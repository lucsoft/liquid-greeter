#include "skwd.h"

#include <errno.h>
#include <glib-unix.h>
#include <json-glib/json-glib.h>
#include <sys/socket.h>
#include <unistd.h>

/* skwd-paper's present-plasma sends a new epoch, three BGRA allocations,
 * and a Vulkan semaphore for each allocation over a local sequenced socket. */
enum { SLOT_COUNT = 3, PACKET_SIZE = 32 };
enum { FRAME = 2, RELEASE = 3, MEMORY = 4, SEMAPHORE = 5, EPOCH = 7, ACK = 8 };

typedef struct {
    int fd, semaphore_fd;
    int width, height;
    guint64 size;
    GLuint texture, memory, semaphore;
} Slot;

struct SkwdStream {
    GSubprocess *process;
    int socket;
    guint watch;
    guint16 epoch;
    Slot slots[SLOT_COUNT];
    guint8 pending[SLOT_COUNT];
    unsigned n_pending;
    gboolean reset;
    GLuint read_fbo;
};

static guint32 read_u32(const guint8 *bytes) {
    guint32 value;
    memcpy(&value, bytes, sizeof(value));
    return GUINT32_FROM_LE(value);
}

static void clear_slot(Slot *slot) {
    g_clear_fd(&slot->fd, NULL);
    g_clear_fd(&slot->semaphore_fd, NULL);
    if (slot->texture) glDeleteTextures(1, &slot->texture);
    if (slot->memory) glDeleteMemoryObjectsEXT(1, &slot->memory);
    if (slot->semaphore) glDeleteSemaphoresEXT(1, &slot->semaphore);
    *slot = (Slot){ .fd = -1, .semaphore_fd = -1 };
}

static void send_control(SkwdStream *stream, guint8 kind, guint8 index) {
    guint8 packet[PACKET_SIZE] = {'S', 'K', 'D', 'G', kind, index, stream->epoch & 0xff, stream->epoch >> 8};
    if (send(stream->socket, packet, sizeof(packet), MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof(packet))
        g_warning("skwd-paper: could not acknowledge a wallpaper buffer");
}

static void receive_packet(SkwdStream *stream, const guint8 *packet, int *fd) {
    const guint16 epoch = packet[6] | (packet[7] << 8);
    const guint8 kind = packet[4], index = packet[5];
    if (kind == EPOCH) {
        /* Defer clearing textures until the GLArea context is current. The
         * renderer waits for ACK before it can send allocations for the epoch. */
        stream->epoch = epoch;
        stream->reset = TRUE;
        return;
    }
    if (epoch != stream->epoch || index >= SLOT_COUNT || stream->reset) return;

    Slot *slot = &stream->slots[index];
    if (kind == MEMORY && *fd >= 0 && slot->fd < 0 && !slot->texture) {
        guint32 width = read_u32(packet + 8), height = read_u32(packet + 12);
        guint64 size = read_u32(packet + 24) | ((guint64)read_u32(packet + 28) << 32);
        if (!width || !height || width > 4096 || height > 4096 || size < (guint64)width * height * 4)
            return;
        slot->width = width;
        slot->height = height;
        slot->size = size;
        slot->fd = g_steal_fd(fd);
    } else if (kind == SEMAPHORE && *fd >= 0 && slot->semaphore_fd < 0 && !slot->semaphore) {
        slot->semaphore_fd = g_steal_fd(fd);
    } else if (kind == FRAME && stream->n_pending < SLOT_COUNT) {
        for (unsigned i = 0; i < stream->n_pending; ++i)
            if (stream->pending[i] == index) return;
        stream->pending[stream->n_pending++] = index;
    }
}

static gboolean read_packets(int socket, GIOCondition condition G_GNUC_UNUSED, gpointer data) {
    SkwdStream *stream = data;
    for (unsigned batch = 0; batch < 24; ++batch) {
        guint8 packet[PACKET_SIZE];
        union { struct cmsghdr aligned; guint8 bytes[CMSG_SPACE(4 * sizeof(int))]; } control;
        struct iovec payload = { .iov_base = packet, .iov_len = sizeof(packet) };
        struct msghdr message = {
            .msg_iov = &payload, .msg_iovlen = 1,
            .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes),
        };
        ssize_t length = recvmsg(socket, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (length < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            return G_SOURCE_CONTINUE;
        if (length <= 0) {
            stream->watch = 0;
            return G_SOURCE_REMOVE;
        }
        int fd = -1;
        for (struct cmsghdr *header = CMSG_FIRSTHDR(&message); header; header = CMSG_NXTHDR(&message, header)) {
            if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) continue;
            const size_t count = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i) {
                int received;
                memcpy(&received, CMSG_DATA(header) + i * sizeof(received), sizeof(received));
                if (fd < 0) fd = received;
                else close(received);
            }
        }
        if (length == sizeof(packet) && !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) &&
            memcmp(packet, "SKDG", 4) == 0)
            receive_packet(stream, packet, &fd);
        g_clear_fd(&fd, NULL);
        if (stream->reset) break;
    }
    return G_SOURCE_CONTINUE;
}

static gboolean import_slot(Slot *slot) {
    if (slot->texture) return TRUE;
    if (slot->fd < 0 || slot->semaphore_fd < 0) return FALSE;
    const GLint dedicated = GL_TRUE;
    glCreateMemoryObjectsEXT(1, &slot->memory);
    glMemoryObjectParameterivEXT(slot->memory, GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated);
    glImportMemoryFdEXT(slot->memory, slot->size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, g_steal_fd(&slot->fd));
    glGenTextures(1, &slot->texture);
    glBindTexture(GL_TEXTURE_2D, slot->texture);
    glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, slot->width, slot->height, slot->memory, 0);
    glGenSemaphoresEXT(1, &slot->semaphore);
    glImportSemaphoreFdEXT(slot->semaphore, GL_HANDLE_TYPE_OPAQUE_FD_EXT, g_steal_fd(&slot->semaphore_fd));
    return glGetError() == GL_NO_ERROR;
}

void skwd_stream_copy_latest(SkwdStream *stream, GLuint texture, int *width, int *height) {
    if (!stream) return;
    if (stream->reset) {
        for (int i = 0; i < SLOT_COUNT; ++i) clear_slot(&stream->slots[i]);
        stream->n_pending = 0;
        stream->reset = FALSE;
        send_control(stream, ACK, 0);
    }
    const GLenum layout = GL_LAYOUT_GENERAL_EXT;
    Slot *latest = NULL;
    glActiveTexture(GL_TEXTURE0);
    for (unsigned i = 0; i < stream->n_pending; ++i) {
        Slot *slot = &stream->slots[stream->pending[i]];
        if (import_slot(slot)) {
            glWaitSemaphoreEXT(slot->semaphore, 0, NULL, 1, &slot->texture, &layout);
            latest = slot;
        } else {
            clear_slot(slot);
            g_warning("skwd-paper: could not import a wallpaper frame");
        }
    }
    if (latest) {
        GLint previous;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous);
        if (!stream->read_fbo) glGenFramebuffers(1, &stream->read_fbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, stream->read_fbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, latest->texture, 0);
        glBindTexture(GL_TEXTURE_2D, texture);
        if (*width != latest->width || *height != latest->height) {
            *width = latest->width;
            *height = latest->height;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, *width, *height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        }
        const GLint bgra[] = { GL_BLUE, GL_GREEN, GL_RED, GL_ALPHA };
        glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, bgra);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, *width, *height);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, previous);
        glFinish(); /* The renderer may write into each slot again after RELEASE. */
    }
    for (unsigned i = 0; i < stream->n_pending; ++i) send_control(stream, RELEASE, stream->pending[i]);
    stream->n_pending = 0;
}

static char *uuid_string(const GLubyte *bytes) {
    GString *result = g_string_sized_new(GL_UUID_SIZE_EXT * 2);
    for (int i = 0; i < GL_UUID_SIZE_EXT; ++i) g_string_append_printf(result, "%02x", bytes[i]);
    return g_string_free(result, FALSE);
}

SkwdStream *skwd_stream_open(const char *wallpaper, int width, int height) {
    if (!wallpaper || !g_path_is_absolute(wallpaper)) return NULL;
    const gboolean scene = g_file_test(wallpaper, G_FILE_TEST_IS_DIR);
    if (!scene && !g_file_test(wallpaper, G_FILE_TEST_IS_REGULAR)) return NULL;
    if (!epoxy_has_gl_extension("GL_EXT_memory_object_fd") || !epoxy_has_gl_extension("GL_EXT_semaphore_fd")) {
        g_warning("skwd-paper: this OpenGL context does not support external memory and semaphores");
        return NULL;
    }
    const char *binary = g_getenv("LIQUID_GREETER_RENDERER");
    if (!binary || !*binary) binary = SKWD_PAPER;
    if (!*binary) return NULL;

    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) != 0) {
        g_warning("skwd-paper: could not create the frame socket: %s", g_strerror(errno));
        return NULL;
    }
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDIN_PIPE);
    g_subprocess_launcher_unsetenv(launcher, "GREETD_SOCK");
    g_subprocess_launcher_setenv(launcher, "SKWD_PAPER_PLASMA_GPU_STREAM", "1", TRUE);
    GLubyte device[GL_UUID_SIZE_EXT], driver[GL_UUID_SIZE_EXT];
    glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, device);
    glGetUnsignedBytevEXT(GL_DRIVER_UUID_EXT, driver);
    g_autofree char *device_uuid = uuid_string(device), *driver_uuid = uuid_string(driver);
    g_subprocess_launcher_setenv(launcher, "SKWD_PAPER_PLASMA_DEVICE_UUID", device_uuid, TRUE);
    g_subprocess_launcher_setenv(launcher, "SKWD_PAPER_PLASMA_DRIVER_UUID", driver_uuid, TRUE);
    g_subprocess_launcher_take_fd(launcher, sockets[1], 3);

    g_autoptr(JsonBuilder) builder = json_builder_new();
    json_builder_begin_object(builder);
    json_builder_set_member_name(builder, "outputs");
    json_builder_begin_array(builder);
    json_builder_add_string_value(builder, "greeter");
    json_builder_end_array(builder);
    json_builder_set_member_name(builder, "source");
    json_builder_begin_object(builder);
    json_builder_set_member_name(builder, "kind");
    json_builder_add_string_value(builder, scene ? "we" : "video");
    json_builder_set_member_name(builder, "path");
    json_builder_add_string_value(builder, wallpaper);
    json_builder_end_object(builder);
    json_builder_set_member_name(builder, "mute");
    json_builder_add_boolean_value(builder, TRUE);
    json_builder_end_object(builder);
    g_autoptr(JsonNode) root = json_builder_get_root(builder);
    g_autofree char *assignment = json_to_string(root, FALSE);
    const double scale = MIN(1., MIN(2560. / width, 1440. / height));
    g_autofree char *size = g_strdup_printf("%dx%d", MAX(2, (int)(width * scale)), MAX(2, (int)(height * scale)));
    const char *argv[] = {binary, "present-plasma", "--assignment", assignment,
        "--stream-size", size, "--stream-fps", "30", "--stream-fd", "3", "--stream-output", "greeter", NULL};
    g_autoptr(GError) error = NULL;
    GSubprocess *process = g_subprocess_launcher_spawnv(launcher, argv, &error);
    if (!process) {
        close(sockets[0]);
        g_warning("skwd-paper: %s", error->message);
        return NULL;
    }
    SkwdStream *stream = g_new0(SkwdStream, 1);
    stream->process = process;
    stream->socket = sockets[0];
    for (int i = 0; i < SLOT_COUNT; ++i) stream->slots[i] = (Slot){ .fd = -1, .semaphore_fd = -1 };
    stream->watch = g_unix_fd_add(stream->socket, G_IO_IN | G_IO_HUP | G_IO_ERR, read_packets, stream);
    return stream;
}

void skwd_stream_close(SkwdStream *stream) {
    if (!stream) return;
    g_clear_handle_id(&stream->watch, g_source_remove);
    close(stream->socket);
    g_subprocess_force_exit(stream->process);
    g_object_unref(stream->process);
    for (int i = 0; i < SLOT_COUNT; ++i) clear_slot(&stream->slots[i]);
    if (stream->read_fbo) glDeleteFramebuffers(1, &stream->read_fbo);
    g_free(stream);
}
