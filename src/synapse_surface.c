// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include <synapse/core.h>

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#ifdef __clang__
#pragma clang diagnostic ignored "-Wc2y-extensions"
#endif
#include <gtk/gtk.h>
#include <gtk-layer-shell/gtk-layer-shell.h>
#include <vte/vte.h>
#pragma GCC diagnostic pop

#define SURFACE_VERSION "0.1.0-alpha.5"
#define CONFIG_LIMIT (64U * 1024U)
#define ARG_MAX_COUNT 8
#define ARG_MAX_SIZE 512
#define ID_MAX_SIZE 64
#define ANIMATION_MS 240
#define FRAME_MS 16

#ifndef SURFACE_DATADIR
#define SURFACE_DATADIR "/usr/share/synapse-surface"
#endif

typedef enum { FORMAT_TEXT, FORMAT_JSON } output_format;

typedef struct {
    char id[ID_MAX_SIZE + 1];
    char desktop_id[ID_MAX_SIZE + 1];
    char arguments[ARG_MAX_COUNT][ARG_MAX_SIZE + 1];
    char *argv[ARG_MAX_COUNT + 1];
    size_t argc;
} provider;

typedef struct {
    provider current;
    GtkWidget *window;
    VteTerminal *terminal;
    int listener;
    int current_height;
    int start_height;
    int target_height;
    int64_t animation_start;
    bool hiding;
    guint animation_source;
    unsigned provider_restarts;
} host_state;

static void usage(FILE *out) {
    fputs("Usage:\n"
          "  synapse-surface status [--format text|json]\n"
          "  synapse-surface swipe down|up [--format text|json]\n"
          "  synapse-surface --version\n", out);
}

static int parse_format(int argc, char **argv, int start, output_format *format) {
    *format = FORMAT_TEXT;
    if (start == argc) return 0;
    if (start + 2 != argc || strcmp(argv[start], "--format") != 0) return -1;
    if (strcmp(argv[start + 1], "text") == 0) return 0;
    if (strcmp(argv[start + 1], "json") == 0) { *format = FORMAT_JSON; return 0; }
    return -1;
}

static bool safe_token(const char *value, size_t maximum) {
    if (!value || !*value || strlen(value) > maximum) return false;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-')) return false;
    return true;
}

static const char *config_path(void) {
    const char *override = getenv("SYNAPSE_SURFACE_PROVIDER");
    return override && *override ? override : SURFACE_DATADIR "/provider.json";
}

static int json_string(json_object *root, const char *key, char *out, size_t size, size_t maximum) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(root, key, &value) || !json_object_is_type(value, json_type_string)) return -1;
    const char *text = json_object_get_string(value);
    return safe_token(text, maximum) && snprintf(out, size, "%s", text) < (int)size ? 0 : -1;
}

static int load_provider(provider *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    struct stat info;
    if (lstat(config_path(), &info) < 0 || !S_ISREG(info.st_mode) ||
        (info.st_uid != getuid() && info.st_uid != 0) || (info.st_mode & 0022)) {
        snprintf(error, error_size, "provider configuration is not a protected regular file");
        return -1;
    }
    size_t size = 0;
    char *text = synapse_read_file(config_path(), CONFIG_LIMIT, &size);
    if (!text) { snprintf(error, error_size, "cannot read provider configuration"); return -1; }
    json_tokener *tokener = json_tokener_new();
    json_object *root = json_tokener_parse_ex(tokener, text, (int)size);
    enum json_tokener_error parse_error = json_tokener_get_error(tokener);
    size_t parsed = (size_t)json_tokener_get_parse_end(tokener);
    while (parsed < size && strchr(" \t\r\n", text[parsed])) parsed++;
    free(text);
    json_tokener_free(tokener);
    if (!root || parse_error != json_tokener_success || parsed != size || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        snprintf(error, error_size, "invalid provider JSON");
        return -1;
    }
    json_object *schema = NULL, *kind = NULL, *arguments = NULL;
    int result = -1;
    if (!json_object_object_get_ex(root, "schema", &schema) || !json_object_is_type(schema, json_type_string) ||
        strcmp(json_object_get_string(schema), "synapse.surface.provider/v1") != 0 ||
        !json_object_object_get_ex(root, "kind", &kind) || !json_object_is_type(kind, json_type_string) ||
        strcmp(json_object_get_string(kind), "terminal") != 0 ||
        json_string(root, "id", out->id, sizeof(out->id), ID_MAX_SIZE) < 0 ||
        json_string(root, "desktopId", out->desktop_id, sizeof(out->desktop_id), ID_MAX_SIZE) < 0 ||
        !json_object_object_get_ex(root, "argv", &arguments) || !json_object_is_type(arguments, json_type_array)) goto done;
    size_t count = json_object_array_length(arguments);
    if (count == 0 || count > ARG_MAX_COUNT) goto done;
    for (size_t i = 0; i < count; i++) {
        json_object *item = json_object_array_get_idx(arguments, i);
        if (!item || !json_object_is_type(item, json_type_string)) goto done;
        const char *argument = json_object_get_string(item);
        if (!argument || !*argument || strlen(argument) > ARG_MAX_SIZE ||
            snprintf(out->arguments[i], sizeof(out->arguments[i]), "%s", argument) >= (int)sizeof(out->arguments[i])) goto done;
        out->argv[i] = out->arguments[i];
    }
    if (out->arguments[0][0] != '/') goto done;
    out->argc = count;
    out->argv[count] = NULL;
    result = 0;
done:
    json_object_put(root);
    if (result < 0) snprintf(error, error_size, "provider configuration violates schema v1");
    return result;
}

static int runtime_paths(char *root, size_t root_size, char *state, size_t state_size,
                         char *lock, size_t lock_size, char *socket_path, size_t socket_size) {
    const char *override = getenv("SYNAPSE_SURFACE_RUNTIME_DIR");
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (override && *override) {
        if (override[0] != '/' || snprintf(root, root_size, "%s", override) >= (int)root_size) return -1;
    } else if (!runtime || runtime[0] != '/' || snprintf(root, root_size, "%s/synapse-surface", runtime) >= (int)root_size) return -1;
    if (synapse_mkdir_p(root, 0700) < 0 || chmod(root, 0700) < 0) return -1;
    return snprintf(state, state_size, "%s/state", root) < (int)state_size &&
           snprintf(lock, lock_size, "%s/lock", root) < (int)lock_size &&
           snprintf(socket_path, socket_size, "%s/control.sock", root) < (int)socket_size ? 0 : -1;
}

static void read_state(const char *path, char out[8]) {
    snprintf(out, 8, "hidden");
    size_t size = 0;
    char *text = synapse_read_file(path, 32, &size);
    if (!text) return;
    while (size && (text[size - 1] == '\n' || text[size - 1] == '\r')) text[--size] = '\0';
    if (strcmp(text, "hidden") == 0 || strcmp(text, "half") == 0 || strcmp(text, "full") == 0) snprintf(out, 8, "%s", text);
    free(text);
}

static int write_state(const char *path, const char *state) {
    char text[16];
    int length = snprintf(text, sizeof(text), "%s\n", state);
    return length > 0 ? synapse_atomic_write(path, text, (size_t)length, 0600) : -1;
}

static int run_quiet(char *const argv[]) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDOUT_FILENO); dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int find_executable(const char *name, char *out, size_t size) {
    const char *path = getenv("PATH");
    if (!path) return -1;
    char *copy = strdup(path);
    if (!copy) return -1;
    int result = -1;
    char *save = NULL;
    for (char *part = strtok_r(copy, ":", &save); part; part = strtok_r(NULL, ":", &save))
        if (snprintf(out, size, "%s/%s", part, name) < (int)size && access(out, X_OK) == 0) { result = 0; break; }
    free(copy);
    return result;
}

static bool overview_action(const char *action) {
    char executable[SYNAPSE_PATH_MAX];
    if (!action || find_executable("synapse-workspaces", executable, sizeof(executable)) < 0)
        return false;
    char *argv[] = {executable, "overview", (char *)action, NULL};
    return run_quiet(argv) == 0;
}

static int connect_control(const char *path) {
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    memcpy(address.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) { close(fd); return -1; }
    return fd;
}

static int launch_host(void) {
    const char *override = getenv("SYNAPSE_SURFACE_SELF");
    char executable[SYNAPSE_PATH_MAX];
    if (override && *override) {
        if (override[0] != '/' || snprintf(executable, sizeof(executable), "%s", override) >= (int)sizeof(executable)) return -1;
    } else {
        ssize_t length = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
        if (length <= 0 || (size_t)length >= sizeof(executable)) return -1;
        executable[length] = '\0';
    }
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        if (setsid() < 0) _exit(125);
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO); dup2(nullfd, STDOUT_FILENO); dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        char *argv[] = {executable, "_host", NULL};
        execv(executable, argv);
        _exit(127);
    }
    return 0;
}

static int send_host(const char *socket_path, const char *command) {
    const char *fake = getenv("SYNAPSE_SURFACE_FAKE_CONTROL");
    if (fake && *fake) {
        if (fake[0] != '/') return -1;
        char *argv[] = {(char *)fake, (char *)command, NULL};
        return run_quiet(argv);
    }
    int fd = connect_control(socket_path);
    if (fd < 0) {
        if (launch_host() < 0) return -1;
        for (int i = 0; i < 80 && fd < 0; i++) { usleep(25000); fd = connect_control(socket_path); }
    }
    if (fd < 0) return -1;
    char line[32];
    int length = snprintf(line, sizeof(line), "%s\n", command);
    ssize_t sent = length > 0 ? send(fd, line, (size_t)length, MSG_NOSIGNAL) : -1;
    close(fd);
    return sent == length ? 0 : -1;
}

static void print_status(output_format format, const provider *current, const char *state,
                         const char *action, bool overview_available) {
    if (format == FORMAT_JSON) {
        fputs("{\"schema\":\"synapse.surface/v1\",\"provider\":", stdout); synapse_json_string(stdout, current->id);
        fputs(",\"desktopId\":", stdout); synapse_json_string(stdout, current->desktop_id);
        fputs(",\"state\":", stdout); synapse_json_string(stdout, state);
        fputs(",\"action\":", stdout); synapse_json_string(stdout, action ? action : "status");
        printf(",\"overviewAvailable\":%s}\n", overview_available ? "true" : "false");
    } else printf("Synapse surface: provider=%s state=%s action=%s\n", current->id, state, action ? action : "status");
}

static int swipe(const char *direction, output_format format) {
    if (strcmp(direction, "down") != 0 && strcmp(direction, "up") != 0) return 2;
    provider current;
    char error[192];
    if (load_provider(&current, error, sizeof(error)) < 0) { fprintf(stderr, "synapse-surface: %s\n", error); return 3; }
    char root[SYNAPSE_PATH_MAX], state_path[SYNAPSE_PATH_MAX], lock_path[SYNAPSE_PATH_MAX], socket_path[SYNAPSE_PATH_MAX];
    if (runtime_paths(root, sizeof(root), state_path, sizeof(state_path), lock_path, sizeof(lock_path), socket_path, sizeof(socket_path)) < 0) return 3;
    int lockfd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lockfd < 0 || flock(lockfd, LOCK_EX) < 0) { if (lockfd >= 0) close(lockfd); return 3; }
    char state[8];
    read_state(state_path, state);
    const char *action = "none";
    const char *command = NULL;
    bool overview_available = false;
    if (strcmp(direction, "down") == 0 && strcmp(state, "hidden") == 0
        && overview_action("dismiss")) {
        overview_available = true; action = "overview-hide";
    } else if (strcmp(direction, "down") == 0 && strcmp(state, "hidden") == 0) {
        command = "SHOW_HALF"; action = "show-half"; snprintf(state, sizeof(state), "half");
    } else if (strcmp(direction, "down") == 0 && strcmp(state, "half") == 0) {
        command = "SHOW_FULL"; action = "expand-full"; snprintf(state, sizeof(state), "full");
    } else if (strcmp(direction, "up") == 0 && strcmp(state, "hidden") != 0) {
        command = "HIDE"; action = "hide"; snprintf(state, sizeof(state), "hidden");
    } else if (strcmp(direction, "up") == 0) {
        overview_available = overview_action("show");
        action = overview_available ? "overview" : "overview-unavailable";
    }
    int result = command && send_host(socket_path, command) < 0 ? 4 : 0;
    if (result == 0 && write_state(state_path, state) < 0) result = 3;
    print_status(format, &current, state, action, overview_available);
    flock(lockfd, LOCK_UN); close(lockfd);
    return result;
}

static int listener_socket(const char *path) {
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) return -1;
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    memcpy(address.sun_path, path, strlen(path) + 1);
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 || chmod(path, 0600) < 0 || listen(fd, 8) < 0) {
        close(fd); unlink(path); return -1;
    }
    return fd;
}

static int monitor_height(GtkWidget *window) {
    GdkDisplay *display = gtk_widget_get_display(window);
    GdkWindow *gdk_window = gtk_widget_get_window(window);
    GdkMonitor *monitor = gdk_window ? gdk_display_get_monitor_at_window(display, gdk_window) : gdk_display_get_primary_monitor(display);
    GdkRectangle geometry = {0};
    if (monitor) gdk_monitor_get_geometry(monitor, &geometry);
    return geometry.height > 1 ? geometry.height : 960;
}

static void set_height(host_state *host, int height) {
    if (height < 1) height = 1;
    host->current_height = height;
    gtk_widget_set_size_request(GTK_WIDGET(host->terminal), -1, height);
    gtk_window_resize(GTK_WINDOW(host->window), 1, 1);
}

static gboolean animation_frame(gpointer data) {
    host_state *host = data;
    int64_t elapsed = g_get_monotonic_time() / 1000 - host->animation_start;
    double progress = elapsed >= ANIMATION_MS ? 1.0 : (double)elapsed / ANIMATION_MS;
    double eased = 1.0 - (1.0 - progress) * (1.0 - progress) * (1.0 - progress);
    int height = host->start_height + (int)((host->target_height - host->start_height) * eased);
    set_height(host, height);
    if (progress < 1.0) return G_SOURCE_CONTINUE;
    set_height(host, host->target_height);
    host->animation_source = 0;
    if (host->hiding) {
        gtk_layer_set_keyboard_mode(GTK_WINDOW(host->window), GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
        gtk_widget_hide(host->window);
    }
    return G_SOURCE_REMOVE;
}

static void animate(host_state *host, int target, bool hiding) {
    if (host->animation_source) { g_source_remove(host->animation_source); host->animation_source = 0; }
    host->start_height = host->current_height > 0 ? host->current_height : 1;
    host->target_height = target;
    host->hiding = hiding;
    host->animation_start = g_get_monotonic_time() / 1000;
    if (!hiding) {
        gtk_widget_show_all(host->window);
        gtk_layer_set_keyboard_mode(GTK_WINDOW(host->window), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
        gtk_widget_grab_focus(GTK_WIDGET(host->terminal));
    }
    host->animation_source = g_timeout_add(FRAME_MS, animation_frame, host);
}

static void apply_host_command(host_state *host, const char *command) {
    int height = monitor_height(host->window);
    if (strcmp(command, "SHOW_HALF") == 0) animate(host, height / 2, false);
    else if (strcmp(command, "SHOW_FULL") == 0) animate(host, height, false);
    else if (strcmp(command, "HIDE") == 0) animate(host, 1, true);
}

static gboolean listener_ready(GIOChannel *channel, GIOCondition condition, gpointer data) {
    (void)channel;
    host_state *host = data;
    if (condition & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) return G_SOURCE_CONTINUE;
    for (;;) {
        int client = accept4(host->listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (client < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (client < 0) break;
        char command[32] = "";
        ssize_t got = read(client, command, sizeof(command) - 1);
        close(client);
        if (got <= 0) continue;
        command[got] = '\0';
        char *newline = strchr(command, '\n');
        if (newline) *newline = '\0';
        apply_host_command(host, command);
    }
    return G_SOURCE_CONTINUE;
}

static void spawn_provider(host_state *host) {
    const char *home = getenv("HOME");
    vte_terminal_spawn_async(host->terminal, VTE_PTY_DEFAULT, home && *home ? home : NULL,
                             host->current.argv, NULL, G_SPAWN_DEFAULT,
                             NULL, NULL, NULL, -1, NULL, NULL, NULL);
}

static gboolean respawn_provider(gpointer data) {
    spawn_provider(data);
    return G_SOURCE_REMOVE;
}

static void provider_exited(VteTerminal *terminal, gint status, gpointer data) {
    (void)terminal; (void)status;
    host_state *host = data;
    if (host->provider_restarts++ < 5) g_timeout_add(250, respawn_provider, host);
}

static int host_main(void) {
    host_state host = {.listener = -1, .current_height = 1};
    char error[192];
    if (load_provider(&host.current, error, sizeof(error)) < 0) return 3;
    char root[SYNAPSE_PATH_MAX], state_path[SYNAPSE_PATH_MAX], lock_path[SYNAPSE_PATH_MAX], socket_path[SYNAPSE_PATH_MAX];
    if (runtime_paths(root, sizeof(root), state_path, sizeof(state_path), lock_path, sizeof(lock_path), socket_path, sizeof(socket_path)) < 0) return 3;
    host.listener = listener_socket(socket_path);
    if (host.listener < 0) return 3;
    int argc = 1;
    char name[] = "synapse-surface";
    char *argv[] = {name, NULL};
    char **arguments = argv;
    if (!gtk_init_check(&argc, &arguments)) { close(host.listener); unlink(socket_path); return 3; }
    host.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_decorated(GTK_WINDOW(host.window), FALSE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(host.window), TRUE);
    gtk_window_set_keep_above(GTK_WINDOW(host.window), TRUE);
    gtk_layer_init_for_window(GTK_WINDOW(host.window));
    gtk_layer_set_namespace(GTK_WINDOW(host.window), "synapse-surface");
    gtk_layer_set_layer(GTK_WINDOW(host.window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_anchor(GTK_WINDOW(host.window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(host.window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(host.window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(host.window), -1);
    gtk_layer_set_keyboard_mode(GTK_WINDOW(host.window), GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    host.terminal = VTE_TERMINAL(vte_terminal_new());
    vte_terminal_set_scrollback_lines(host.terminal, 10000);
    vte_terminal_set_mouse_autohide(host.terminal, TRUE);
    gtk_container_add(GTK_CONTAINER(host.window), GTK_WIDGET(host.terminal));
    set_height(&host, 1);
    g_signal_connect(host.terminal, "child-exited", G_CALLBACK(provider_exited), &host);
    spawn_provider(&host);
    GIOChannel *channel = g_io_channel_unix_new(host.listener);
    g_io_add_watch(channel, G_IO_IN | G_IO_HUP | G_IO_ERR | G_IO_NVAL, listener_ready, &host);
    gtk_main();
    g_io_channel_unref(channel);
    close(host.listener);
    unlink(socket_path);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "_host") == 0) return host_main();
    if (argc == 2 && strcmp(argv[1], "--version") == 0) { printf("synapse-surface %s\n", SURFACE_VERSION); return 0; }
    output_format format;
    if (argc >= 2 && strcmp(argv[1], "status") == 0) {
        if (parse_format(argc, argv, 2, &format) < 0) goto invalid;
        provider current; char error[192];
        if (load_provider(&current, error, sizeof(error)) < 0) { fprintf(stderr, "synapse-surface: %s\n", error); return 3; }
        char root[SYNAPSE_PATH_MAX], state_path[SYNAPSE_PATH_MAX], lock_path[SYNAPSE_PATH_MAX], socket_path[SYNAPSE_PATH_MAX], state[8];
        if (runtime_paths(root, sizeof(root), state_path, sizeof(state_path), lock_path, sizeof(lock_path), socket_path, sizeof(socket_path)) < 0) return 3;
        read_state(state_path, state); print_status(format, &current, state, NULL, false); return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "swipe") == 0) {
        if (parse_format(argc, argv, 3, &format) < 0) goto invalid;
        return swipe(argv[2], format);
    }
invalid:
    usage(stderr);
    return 2;
}
