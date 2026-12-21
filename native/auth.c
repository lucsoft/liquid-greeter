#include "auth.h"
#include "pam-method.h"
#include <json-glib/json-glib.h>

static JsonParser *request(GIOStream *stream, JsonBuilder *builder) {
    g_autoptr(JsonNode) root = json_builder_get_root(builder);
    g_autofree char *payload = json_to_string(root, FALSE);
    GOutputStream *out = g_io_stream_get_output_stream(stream);
    GInputStream *in = g_io_stream_get_input_stream(stream);
    guint32 length = strlen(payload);
    gsize received = 0;
    if (!g_output_stream_write_all(out, &length, sizeof(length), NULL, NULL, NULL) ||
        !g_output_stream_write_all(out, payload, length, NULL, NULL, NULL) ||
        !g_input_stream_read_all(in, &length, sizeof(length), &received, NULL, NULL) ||
        received != sizeof(length) || !length || length > 65536)
        return NULL;

    g_autofree char *reply = g_malloc(length);
    if (!g_input_stream_read_all(in, reply, length, &received, NULL, NULL) ||
        received != length)
        return NULL;

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, reply, length, NULL) ||
        !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
        return NULL;
    return g_steal_pointer(&parser);
}

static JsonBuilder *message(const char *type) {
    JsonBuilder *builder = json_builder_new();
    json_builder_begin_object(builder);
    json_builder_set_member_name(builder, "type");
    json_builder_add_string_value(builder, type);
    return builder;
}

static const char *member(JsonParser *reply, const char *name) {
    if (!reply) return "";
    JsonObject *object = json_node_get_object(json_parser_get_root(reply));
    JsonNode *value = json_object_get_member(object, name);
    return value && json_node_get_value_type(value) == G_TYPE_STRING
        ? json_node_get_string(value) : "";
}

const char *greeter_login(const char *socket_path, const char *username,
                          const char *secret, gboolean pin, char *const *command) {
    const char *failure = "Der Anmeldedienst ist gerade nicht erreichbar.";
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_timeout(client, 15);
    g_autoptr(GSocketAddress) address = g_unix_socket_address_new(socket_path);
    g_autoptr(GSocketConnection) connection =
        g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
    if (!connection) return failure;

    GIOStream *stream = G_IO_STREAM(connection);
    g_autoptr(JsonBuilder) builder = message("create_session");
    json_builder_set_member_name(builder, "username");
    json_builder_add_string_value(builder, username);
    json_builder_end_object(builder);
    g_autoptr(JsonParser) reply = request(stream, builder);

    gboolean sent_method = FALSE, sent_secret = FALSE;
    for (unsigned prompts = 0; prompts < 16 && g_str_equal(member(reply, "type"), "auth_message"); prompts++) {
        const char *prompt = member(reply, "auth_message_type");
        gboolean asks_secret = g_str_equal(prompt, "secret");
        gboolean asks_method = g_str_equal(prompt, "visible") &&
            g_str_equal(member(reply, "auth_message"), LIQUID_METHOD_PROMPT);
        if ((asks_secret && (sent_secret || (pin && !sent_method))) ||
            (asks_method && (sent_method || sent_secret)) ||
            (!asks_secret && !asks_method && !g_str_equal(prompt, "info") && !g_str_equal(prompt, "error"))) {
            failure = "Diese Anmeldung benötigt eine zusätzliche PAM-Eingabe.";
            break;
        }
        g_clear_object(&builder);
        builder = message("post_auth_message_response");
        json_builder_set_member_name(builder, "response");
        if (asks_method) json_builder_add_string_value(builder, pin ? "pin" : "password");
        else if (asks_secret) json_builder_add_string_value(builder, secret);
        else json_builder_add_null_value(builder);
        sent_secret |= asks_secret;
        sent_method |= asks_method;
        json_builder_end_object(builder);
        g_clear_object(&reply);
        reply = request(stream, builder);
    }

    if (g_str_equal(member(reply, "type"), "success")) {
        g_clear_object(&builder);
        builder = message("start_session");
        json_builder_set_member_name(builder, "cmd");
        json_builder_begin_array(builder);
        for (char *const *arg = command; *arg; arg++) json_builder_add_string_value(builder, *arg);
        json_builder_end_array(builder);
        json_builder_set_member_name(builder, "env");
        json_builder_begin_array(builder);
        json_builder_add_string_value(builder, "XDG_SESSION_TYPE=wayland");
        json_builder_end_array(builder);
        json_builder_end_object(builder);
        g_clear_object(&reply);
        reply = request(stream, builder);
        if (g_str_equal(member(reply, "type"), "success")) return NULL;
        failure = "Die Sitzung konnte nicht gestartet werden.";
    } else if (g_str_equal(member(reply, "error_type"), "auth_error")) {
        failure = "Das hat nicht geklappt. Versuch es noch einmal.";
    }

    if (reply) {
        g_clear_object(&builder);
        builder = message("cancel_session");
        json_builder_end_object(builder);
        g_clear_object(&reply);
        reply = request(stream, builder);
    }
    return failure;
}
