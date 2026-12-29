// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <synapse/core.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <poll.h>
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
#include <time.h>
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

#define SURFACE_VERSION "0.1.0-alpha.7"
#define CONFIG_LIMIT (64U * 1024U)
#define CAPTURE_LIMIT (512U * 1024U)
#define ARG_MAX_COUNT 8
#define ARG_MAX_SIZE 512
#define ID_MAX_SIZE 64
#define ADDR_MAX_SIZE 32
#define WS_MAX_SIZE 96
#define ANIMATION_MS 240
#define FRAME_MS 16

#ifndef SURFACE_DATADIR
#define SURFACE_DATADIR "/usr/share/synapse-surface"
#endif

typedef enum { FORMAT_TEXT, FORMAT_JSON } output_format;
typedef enum { PROVIDER_TERMINAL, PROVIDER_WINDOW } provider_kind;
typedef enum { HYPR_MODE_UNKNOWN, HYPR_MODE_LUA, HYPR_MODE_LEGACY } hypr_mode;

typedef struct {
    provider_kind kind;
    char id[ID_MAX_SIZE + 1];
    char desktop_id[ID_MAX_SIZE + 1];
    char window_class[ID_MAX_SIZE + 1];
    char arguments[ARG_MAX_COUNT][ARG_MAX_SIZE + 1];
    char *argv[ARG_MAX_COUNT + 1];
    size_t argc;
} provider;

typedef struct {
    int x;
    int y;
    int logical_w;
    int logical_h;
    int top_reserved;
    char workspace[WS_MAX_SIZE + 1];
} monitor_geometry;

typedef struct {
    bool found;
    char address[ADDR_MAX_SIZE + 1];
    bool floating;
    bool pinned;
    int fullscreen;
} client_observation;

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
          "  synapse-surface restore [--format text|json]\n"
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

static bool valid_window_address(const char *value) {
    if (!value || value[0] != '0' || (value[1] != 'x' && value[1] != 'X')) return false;
    size_t len = strlen(value);
    if (len < 3 || len > ADDR_MAX_SIZE) return false;
    for (size_t i = 2; i < len; i++)
        if (!isxdigit((unsigned char)value[i])) return false;
    return true;
}

static bool valid_workspace_token(const char *value) {
    if (!value || !*value || strlen(value) > 72) return false;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' ||
              *p == '-' || *p == ':')) return false;
    return true;
}

static bool all_digits(const char *value) {
    if (!value || !*value) return false;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if (*p < '0' || *p > '9') return false;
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
        !json_object_object_get_ex(root, "kind", &kind) || !json_object_is_type(kind, json_type_string)) goto done;
    const char *kind_str = json_object_get_string(kind);
    if (strcmp(kind_str, "terminal") == 0) {
        out->kind = PROVIDER_TERMINAL;
    } else if (strcmp(kind_str, "window") == 0) {
        out->kind = PROVIDER_WINDOW;
        if (json_string(root, "windowClass", out->window_class, sizeof(out->window_class), ID_MAX_SIZE) < 0)
            goto done;
    } else {
        goto done;
    }
    if (json_string(root, "id", out->id, sizeof(out->id), ID_MAX_SIZE) < 0 ||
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

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return -1;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int run_capture(char *const argv[], char **out, size_t *size_out, int timeout_ms) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC | O_NONBLOCK) < 0) return -1;
    pid_t child = fork();
    if (child < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (child == 0) {
        close(pipefd[0]);
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        if (dup2(pipefd[1], STDOUT_FILENO) < 0) _exit(126);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    size_t cap = 4096, used = 0;
    char *buf = malloc(cap + 1);
    if (!buf) {
        kill(child, SIGKILL);
        (void)waitpid(child, NULL, 0);
        close(pipefd[0]);
        return -1;
    }
    bool eof = false, done = false;
    int status = 0;
    int64_t started = monotonic_ms();
    for (;;) {
        if (!eof) {
            struct pollfd pfd = {.fd = pipefd[0], .events = POLLIN | POLLHUP};
            (void)poll(&pfd, 1, 20);
            for (;;) {
                if (used == cap) {
                    if (cap >= CAPTURE_LIMIT) goto fail;
                    size_t next = cap * 2;
                    if (next > CAPTURE_LIMIT) next = CAPTURE_LIMIT;
                    char *grown = realloc(buf, next + 1);
                    if (!grown) goto fail;
                    buf = grown;
                    cap = next;
                }
                ssize_t n = read(pipefd[0], buf + used, cap - used);
                if (n > 0) { used += (size_t)n; continue; }
                if (n == 0) eof = true;
                else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) goto fail;
                break;
            }
        }
        if (!done) {
            pid_t r = waitpid(child, &status, WNOHANG);
            if (r == child) done = true;
            else if (r < 0 && errno != EINTR) goto fail_no_child;
        }
        if (done && eof) break;
        int64_t now = monotonic_ms();
        if (started < 0 || now < 0 || now - started > timeout_ms) goto fail;
    }
    close(pipefd[0]);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(buf);
        return -1;
    }
    buf[used] = '\0';
    *out = buf;
    *size_out = used;
    return 0;

fail:
    kill(child, SIGKILL);
    (void)waitpid(child, NULL, 0);
fail_no_child:
    close(pipefd[0]);
    free(buf);
    return -1;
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

static int resolve_hyprctl(char *out, size_t size) {
    const char *override = getenv("SYNAPSE_SURFACE_HYPRCTL");
    if (override && *override) {
        if (override[0] != '/' || snprintf(out, size, "%s", override) >= (int)size) return -1;
        return access(out, X_OK) == 0 ? 0 : -1;
    }
    if (find_executable("hyprctl", out, size) == 0) return 0;
    if (snprintf(out, size, "/usr/bin/hyprctl") < (int)size && access(out, X_OK) == 0) return 0;
    return -1;
}

static hypr_mode detect_hypr_mode(const char *hyprctl_bin) {
    static hypr_mode cached = HYPR_MODE_UNKNOWN;
    if (cached != HYPR_MODE_UNKNOWN) return cached;
    char *argv[] = {(char *)hyprctl_bin, "dispatch", "hl.dsp.no_op()", NULL};
    char *out = NULL;
    size_t len = 0;
    int rc = run_capture(argv, &out, &len, 2000);
    bool lua_ok = rc == 0 && out &&
                  ((len == 2 && memcmp(out, "ok", 2) == 0) ||
                   (len == 3 && memcmp(out, "ok\n", 3) == 0));
    free(out);
    cached = lua_ok ? HYPR_MODE_LUA : HYPR_MODE_LEGACY;
    return cached;
}

static int hypr_dispatch_checked(char *const argv[]) {
    char *out = NULL;
    size_t len = 0;
    int rc = run_capture(argv, &out, &len, 2500);
    bool ok = rc == 0 && out &&
              ((len == 2 && memcmp(out, "ok", 2) == 0) ||
               (len == 3 && memcmp(out, "ok\n", 3) == 0));
    free(out);
    return ok ? 0 : -1;
}

static int hypr_dispatch_lua_expr(const char *hyprctl_bin, char *expr) {
    char *argv[] = {(char *)hyprctl_bin, "dispatch", expr, NULL};
    return hypr_dispatch_checked(argv);
}

static int query_active_monitor(const char *hyprctl_bin, monitor_geometry *mon) {
    memset(mon, 0, sizeof(*mon));
    mon->logical_w = 1280;
    mon->logical_h = 800;
    snprintf(mon->workspace, sizeof(mon->workspace), "1");

    char *argv[] = {(char *)hyprctl_bin, "monitors", "-j", NULL};
    char *raw = NULL;
    size_t len = 0;
    if (run_capture(argv, &raw, &len, 2500) < 0 || !raw) return -1;
    json_object *arr = json_tokener_parse(raw);
    free(raw);
    if (!arr || !json_object_is_type(arr, json_type_array) || json_object_array_length(arr) == 0) {
        if (arr) json_object_put(arr);
        return -1;
    }

    json_object *chosen = json_object_array_get_idx(arr, 0);
    for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *item = json_object_array_get_idx(arr, i);
        json_object *focused = NULL;
        if (item && json_object_object_get_ex(item, "focused", &focused) && json_object_get_boolean(focused)) {
            chosen = item;
            break;
        }
    }

    json_object *jx = NULL, *jy = NULL, *jw = NULL, *jh = NULL, *jscale = NULL, *jres = NULL, *jws = NULL;
    if (json_object_object_get_ex(chosen, "x", &jx)) mon->x = json_object_get_int(jx);
    if (json_object_object_get_ex(chosen, "y", &jy)) mon->y = json_object_get_int(jy);
    int raw_w = json_object_object_get_ex(chosen, "width", &jw) ? json_object_get_int(jw) : 1280;
    int raw_h = json_object_object_get_ex(chosen, "height", &jh) ? json_object_get_int(jh) : 800;
    double scale = json_object_object_get_ex(chosen, "scale", &jscale) ? json_object_get_double(jscale) : 1.0;
    if (scale < 0.25 || scale > 8.0) scale = 1.0;
    mon->logical_w = (int)((double)raw_w / scale + 0.5);
    mon->logical_h = (int)((double)raw_h / scale + 0.5);
    if (mon->logical_w < 320) mon->logical_w = 1280;
    if (mon->logical_h < 240) mon->logical_h = 800;

    if (json_object_object_get_ex(chosen, "reserved", &jres) &&
        json_object_is_type(jres, json_type_array) && json_object_array_length(jres) >= 2) {
        int top_r = json_object_get_int(json_object_array_get_idx(jres, 1));
        if (top_r >= 0 && top_r < mon->logical_h / 3) mon->top_reserved = top_r;
    }

    if (json_object_object_get_ex(chosen, "activeWorkspace", &jws) && json_object_is_type(jws, json_type_object)) {
        json_object *jname = NULL;
        const char *ws_name = json_object_object_get_ex(jws, "name", &jname) ? json_object_get_string(jname) : NULL;
        if (ws_name && valid_workspace_token(ws_name)) {
            if (all_digits(ws_name) || strncmp(ws_name, "name:", 5) == 0 || strncmp(ws_name, "special:", 8) == 0)
                snprintf(mon->workspace, sizeof(mon->workspace), "%s", ws_name);
            else
                snprintf(mon->workspace, sizeof(mon->workspace), "name:%s", ws_name);
        }
    }

    json_object_put(arr);
    return 0;
}

static int find_provider_window(const char *hyprctl_bin, const provider *p, client_observation *obs) {
    memset(obs, 0, sizeof(*obs));
    char *argv[] = {(char *)hyprctl_bin, "clients", "-j", NULL};
    char *raw = NULL;
    size_t len = 0;
    if (run_capture(argv, &raw, &len, 2500) < 0 || !raw) return -1;
    json_object *arr = json_tokener_parse(raw);
    free(raw);
    if (!arr || !json_object_is_type(arr, json_type_array)) {
        if (arr) json_object_put(arr);
        return -1;
    }

    for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *c = json_object_array_get_idx(arr, i);
        if (!c || !json_object_is_type(c, json_type_object)) continue;
        json_object *jcls = NULL, *jinit = NULL, *jaddr = NULL, *jfloat = NULL, *jpin = NULL, *jfs = NULL;
        const char *cls = json_object_object_get_ex(c, "class", &jcls) ? json_object_get_string(jcls) : "";
        const char *icls = json_object_object_get_ex(c, "initialClass", &jinit) ? json_object_get_string(jinit) : "";
        const char *addr = json_object_object_get_ex(c, "address", &jaddr) ? json_object_get_string(jaddr) : "";
        if ((cls && strcmp(cls, p->window_class) == 0) || (icls && strcmp(icls, p->window_class) == 0)) {
            if (!valid_window_address(addr)) continue;
            obs->found = true;
            snprintf(obs->address, sizeof(obs->address), "%s", addr);
            if (json_object_object_get_ex(c, "floating", &jfloat)) obs->floating = json_object_get_boolean(jfloat);
            if (json_object_object_get_ex(c, "pinned", &jpin)) obs->pinned = json_object_get_boolean(jpin);
            if (json_object_object_get_ex(c, "fullscreen", &jfs)) obs->fullscreen = json_object_get_int(jfs);
            break;
        }
    }

    json_object_put(arr);
    return 0;
}

static int spawn_detached_provider(const provider *p) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        if (setsid() < 0) _exit(125);
        pid_t grand = fork();
        if (grand < 0) _exit(126);
        if (grand > 0) _exit(0);
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        const char *home = getenv("HOME");
        if (home && home[0] == '/') {
            if (chdir(home) != 0) {
                /* keep existing working directory if home is inaccessible */
            }
            const char *cur_path = getenv("PATH");
            char full_path[4096];
            int n = snprintf(full_path, sizeof(full_path),
                             "%s/.gemini/antigravity-cli/bin:%s/.cargo/bin:%s/.local/bin:%s:/opt/rocm/bin",
                             home, home, home,
                             (cur_path && *cur_path) ? cur_path : "/usr/local/sbin:/usr/local/bin:/usr/bin");
            if (n > 0 && (size_t)n < sizeof(full_path)) setenv("PATH", full_path, 1);
        }
        execv(p->argv[0], p->argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int ensure_provider_window(const char *hyprctl_bin, const provider *p, client_observation *obs) {
    if (find_provider_window(hyprctl_bin, p, obs) < 0) return -1;
    if (obs->found) return 0;
    if (spawn_detached_provider(p) < 0) return -1;
    struct timespec nap = {.tv_sec = 0, .tv_nsec = 40 * 1000 * 1000};
    for (int i = 0; i < 100; i++) {
        nanosleep(&nap, NULL);
        if (find_provider_window(hyprctl_bin, p, obs) == 0 && obs->found) return 0;
    }
    return -1;
}

static int hypr_move_workspace(const char *bin, hypr_mode mode, const char *addr, const char *ws) {
    if (mode == HYPR_MODE_LUA) {
        char expr[256];
        int n = snprintf(expr, sizeof(expr),
                         "hl.dsp.window.move({ workspace = \"%s\", follow = false, window = \"address:%s\" })",
                         ws, addr);
        return (n > 0 && (size_t)n < sizeof(expr)) ? hypr_dispatch_lua_expr(bin, expr) : -1;
    }
    char target[160];
    int n = snprintf(target, sizeof(target), "%s,address:%s", ws, addr);
    if (n <= 0 || (size_t)n >= sizeof(target)) return -1;
    char *argv[] = {(char *)bin, "dispatch", "movetoworkspacesilent", target, NULL};
    return hypr_dispatch_checked(argv);
}

static bool is_auth_prompt_class(const char *cls) {
    if (!cls || !*cls) return false;
    return strcmp(cls, "hyprpolkitagent") == 0 ||
           strcmp(cls, "gcr-prompter") == 0 ||
           strcmp(cls, "org.kde.polkit-kde-authentication-agent-1") == 0 ||
           strncmp(cls, "pinentry", 8) == 0 ||
           strncmp(cls, "Pinentry", 8) == 0;
}

static int hypr_set_float(const char *bin, hypr_mode mode, const client_observation *obs, bool want_float) {
    if (obs->floating == want_float) return 0;
    if (mode == HYPR_MODE_LUA) {
        char expr[160];
        int n = snprintf(expr, sizeof(expr),
                         "hl.dsp.window.float({ action = \"%s\", window = \"address:%s\" })",
                         want_float ? "on" : "off", obs->address);
        return (n > 0 && (size_t)n < sizeof(expr)) ? hypr_dispatch_lua_expr(bin, expr) : -1;
    }
    char sel[64];
    snprintf(sel, sizeof(sel), "address:%s", obs->address);
    char *argv[] = {(char *)bin, "dispatch", want_float ? "setfloating" : "settiled", sel, NULL};
    return hypr_dispatch_checked(argv);
}

static int hypr_set_pin(const char *bin, hypr_mode mode, const client_observation *obs, bool want_pin) {
    if (obs->pinned == want_pin) return 0;
    if (mode == HYPR_MODE_LUA) {
        char expr[160];
        int n = snprintf(expr, sizeof(expr),
                         "hl.dsp.window.pin({ window = \"address:%s\" })",
                         obs->address);
        return (n > 0 && (size_t)n < sizeof(expr)) ? hypr_dispatch_lua_expr(bin, expr) : -1;
    }
    char sel[64];
    snprintf(sel, sizeof(sel), "address:%s", obs->address);
    char *argv[] = {(char *)bin, "dispatch", "pin", sel, NULL};
    return hypr_dispatch_checked(argv);
}

static int hypr_unset_fullscreen(const char *bin, hypr_mode mode, const client_observation *obs) {
    if (obs->fullscreen == 0) return 0;
    if (mode == HYPR_MODE_LUA) {
        char expr[192];
        int n = snprintf(expr, sizeof(expr),
                         "hl.dsp.window.fullscreen({ mode = \"fullscreen\", action = \"unset\", window = \"address:%s\" })",
                         obs->address);
        return (n > 0 && (size_t)n < sizeof(expr)) ? hypr_dispatch_lua_expr(bin, expr) : -1;
    }
    return 0;
}

static void hypr_raise_and_focus_top(const char *bin, hypr_mode mode, const char *addr) {
    if (mode == HYPR_MODE_LUA) {
        char expr[192];
        snprintf(expr, sizeof(expr),
                 "hl.dsp.window.alter_zorder({ mode = \"top\", window = \"address:%s\" })", addr);
        (void)hypr_dispatch_lua_expr(bin, expr);
        snprintf(expr, sizeof(expr), "hl.dsp.focus({ window = \"address:%s\" })", addr);
        (void)hypr_dispatch_lua_expr(bin, expr);
        return;
    }
    char arg_zo[96], arg_fc[64];
    snprintf(arg_zo, sizeof(arg_zo), "top,address:%s", addr);
    snprintf(arg_fc, sizeof(arg_fc), "address:%s", addr);
    char *zo[] = {(char *)bin, "dispatch", "alterzorder", arg_zo, NULL};
    char *fc[] = {(char *)bin, "dispatch", "focuswindow", arg_fc, NULL};
    (void)hypr_dispatch_checked(zo);
    (void)hypr_dispatch_checked(fc);
}

static void raise_active_auth_prompts(const char *hyprctl_bin, hypr_mode mode) {
    char *argv[] = {(char *)hyprctl_bin, "clients", "-j", NULL};
    char *raw = NULL;
    size_t len = 0;
    if (run_capture(argv, &raw, &len, 2500) < 0 || !raw) return;
    json_object *arr = json_tokener_parse(raw);
    free(raw);
    if (!arr || !json_object_is_type(arr, json_type_array)) {
        if (arr) json_object_put(arr);
        return;
    }
    for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *c = json_object_array_get_idx(arr, i);
        if (!c || !json_object_is_type(c, json_type_object)) continue;
        json_object *jcls = NULL, *jinit = NULL, *jaddr = NULL, *jfloat = NULL, *jpin = NULL, *jmap = NULL;
        if (json_object_object_get_ex(c, "mapped", &jmap) && !json_object_get_boolean(jmap)) continue;
        const char *cls = json_object_object_get_ex(c, "class", &jcls) ? json_object_get_string(jcls) : "";
        const char *icls = json_object_object_get_ex(c, "initialClass", &jinit) ? json_object_get_string(jinit) : "";
        const char *addr = json_object_object_get_ex(c, "address", &jaddr) ? json_object_get_string(jaddr) : "";
        if ((is_auth_prompt_class(cls) || is_auth_prompt_class(icls)) && valid_window_address(addr)) {
            client_observation aobs;
            memset(&aobs, 0, sizeof(aobs));
            aobs.found = true;
            snprintf(aobs.address, sizeof(aobs.address), "%s", addr);
            if (json_object_object_get_ex(c, "floating", &jfloat)) aobs.floating = json_object_get_boolean(jfloat);
            if (json_object_object_get_ex(c, "pinned", &jpin)) aobs.pinned = json_object_get_boolean(jpin);
            if (!aobs.floating && hypr_set_float(hyprctl_bin, mode, &aobs, true) == 0) aobs.floating = true;
            if (aobs.floating && !aobs.pinned && hypr_set_pin(hyprctl_bin, mode, &aobs, true) == 0) aobs.pinned = true;
            hypr_raise_and_focus_top(hyprctl_bin, mode, aobs.address);
        }
    }
    json_object_put(arr);
}

static int hypr_place_and_focus(const char *bin, hypr_mode mode, const char *addr, int x, int y, int w, int h) {
    if (mode == HYPR_MODE_LUA) {
        char expr[192];
        snprintf(expr, sizeof(expr),
                 "hl.dsp.window.resize({ x = %d, y = %d, relative = false, window = \"address:%s\" })",
                 w, h, addr);
        if (hypr_dispatch_lua_expr(bin, expr) < 0) return -1;
        snprintf(expr, sizeof(expr),
                 "hl.dsp.window.move({ x = %d, y = %d, relative = false, window = \"address:%s\" })",
                 x, y, addr);
        if (hypr_dispatch_lua_expr(bin, expr) < 0) return -1;
        snprintf(expr, sizeof(expr),
                 "hl.dsp.window.alter_zorder({ mode = \"top\", window = \"address:%s\" })", addr);
        (void)hypr_dispatch_lua_expr(bin, expr);
        snprintf(expr, sizeof(expr), "hl.dsp.focus({ window = \"address:%s\" })", addr);
        return hypr_dispatch_lua_expr(bin, expr);
    }
    char arg1[128], arg2[128], arg3[96], arg4[64];
    snprintf(arg1, sizeof(arg1), "exact %d %d,address:%s", w, h, addr);
    snprintf(arg2, sizeof(arg2), "exact %d %d,address:%s", x, y, addr);
    snprintf(arg3, sizeof(arg3), "top,address:%s", addr);
    snprintf(arg4, sizeof(arg4), "address:%s", addr);
    char *rz[] = {(char *)bin, "dispatch", "resizewindowpixel", arg1, NULL};
    char *mv[] = {(char *)bin, "dispatch", "movewindowpixel", arg2, NULL};
    char *zo[] = {(char *)bin, "dispatch", "alterzorder", arg3, NULL};
    char *fc[] = {(char *)bin, "dispatch", "focuswindow", arg4, NULL};
    if (hypr_dispatch_checked(rz) < 0 || hypr_dispatch_checked(mv) < 0) return -1;
    (void)hypr_dispatch_checked(zo);
    return hypr_dispatch_checked(fc);
}

static int hypr_focus_only(const char *bin, hypr_mode mode, const char *addr) {
    if (mode == HYPR_MODE_LUA) {
        char expr[128];
        snprintf(expr, sizeof(expr), "hl.dsp.focus({ window = \"address:%s\" })", addr);
        return hypr_dispatch_lua_expr(bin, expr);
    }
    char sel[64];
    snprintf(sel, sizeof(sel), "address:%s", addr);
    char *argv[] = {(char *)bin, "dispatch", "focuswindow", sel, NULL};
    return hypr_dispatch_checked(argv);
}

static int apply_window_command(const provider *p, const char *command) {
    const char *fake = getenv("SYNAPSE_SURFACE_FAKE_CONTROL");
    if (fake && *fake) {
        if (fake[0] != '/') return -1;
        char *argv[] = {(char *)fake, (char *)command, NULL};
        return run_quiet(argv);
    }
    char hyprctl_bin[SYNAPSE_PATH_MAX];
    if (resolve_hyprctl(hyprctl_bin, sizeof(hyprctl_bin)) < 0) return -1;
    hypr_mode mode = detect_hypr_mode(hyprctl_bin);

    if (strcmp(command, "HIDE") == 0) {
        client_observation obs;
        if (find_provider_window(hyprctl_bin, p, &obs) < 0) return -1;
        if (!obs.found) return 0;
        (void)hypr_set_pin(hyprctl_bin, mode, &obs, false);
        return hypr_move_workspace(hyprctl_bin, mode, obs.address, "special:synapse-surface");
    }

    monitor_geometry mon;
    if (query_active_monitor(hyprctl_bin, &mon) < 0) return -1;
    client_observation obs;
    if (ensure_provider_window(hyprctl_bin, p, &obs) < 0) return -1;

    if (strcmp(command, "RESTORE") == 0) {
        (void)hypr_unset_fullscreen(hyprctl_bin, mode, &obs);
        (void)hypr_set_pin(hyprctl_bin, mode, &obs, false);
        (void)find_provider_window(hyprctl_bin, p, &obs);
        if (!obs.found) return -1;
        (void)hypr_set_float(hyprctl_bin, mode, &obs, false);
        if (hypr_move_workspace(hyprctl_bin, mode, obs.address, mon.workspace) < 0) return -1;
        return hypr_focus_only(hyprctl_bin, mode, obs.address);
    }

    bool full = strcmp(command, "SHOW_FULL") == 0;
    int usable_h = mon.logical_h - mon.top_reserved;
    if (usable_h < 200) usable_h = mon.logical_h;
    int target_h = full ? usable_h : (usable_h / 2);
    int target_y = mon.y + mon.top_reserved;

    (void)hypr_unset_fullscreen(hyprctl_bin, mode, &obs);
    if (!obs.pinned) {
        if (hypr_move_workspace(hyprctl_bin, mode, obs.address, mon.workspace) < 0) return -1;
        if (find_provider_window(hyprctl_bin, p, &obs) < 0 || !obs.found) return -1;
    }
    if (hypr_set_float(hyprctl_bin, mode, &obs, true) < 0) return -1;
    if (find_provider_window(hyprctl_bin, p, &obs) < 0 || !obs.found) return -1;
    if (hypr_set_pin(hyprctl_bin, mode, &obs, true) < 0) return -1;
    if (hypr_place_and_focus(hyprctl_bin, mode, obs.address, mon.x, target_y, mon.logical_w, target_h) < 0)
        return -1;
    raise_active_auth_prompts(hyprctl_bin, mode);
    return 0;
}

static bool window_provider_overlay_active(const provider *p) {
    const char *fake = getenv("SYNAPSE_SURFACE_FAKE_CONTROL");
    if (fake && *fake) return true;
    char hyprctl_bin[SYNAPSE_PATH_MAX];
    if (resolve_hyprctl(hyprctl_bin, sizeof(hyprctl_bin)) < 0) return false;
    client_observation obs;
    return find_provider_window(hyprctl_bin, p, &obs) == 0 && obs.found && obs.floating && obs.pinned;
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

static int dispatch_provider(const provider *current, const char *socket_path, const char *command) {
    if (current->kind == PROVIDER_WINDOW) return apply_window_command(current, command);
    return send_host(socket_path, command);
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

static int restore_provider(output_format format) {
    provider current;
    char error[192];
    if (load_provider(&current, error, sizeof(error)) < 0) { fprintf(stderr, "synapse-surface: %s\n", error); return 3; }
    char root[SYNAPSE_PATH_MAX], state_path[SYNAPSE_PATH_MAX], lock_path[SYNAPSE_PATH_MAX], socket_path[SYNAPSE_PATH_MAX];
    if (runtime_paths(root, sizeof(root), state_path, sizeof(state_path), lock_path, sizeof(lock_path), socket_path, sizeof(socket_path)) < 0) return 3;
    int lockfd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lockfd < 0 || flock(lockfd, LOCK_EX) < 0) { if (lockfd >= 0) close(lockfd); return 3; }

    int result = 0;
    const char *state = "hidden";
    const char *action = "restore";
    if (current.kind == PROVIDER_WINDOW) {
        if (apply_window_command(&current, "RESTORE") < 0) result = 4;
        else if (write_state(state_path, "hidden") < 0) result = 3;
    } else {
        state = "half";
        action = "show-half";
        if (send_host(socket_path, "SHOW_HALF") < 0) result = 4;
        else if (write_state(state_path, "half") < 0) result = 3;
    }
    if (result == 0) print_status(format, &current, state, action, false);
    flock(lockfd, LOCK_UN);
    close(lockfd);
    return result;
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
    if (current.kind == PROVIDER_WINDOW && strcmp(state, "hidden") != 0 && !window_provider_overlay_active(&current)) {
        snprintf(state, sizeof(state), "hidden");
    }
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
    int result = command && dispatch_provider(&current, socket_path, command) < 0 ? 4 : 0;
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
    if (load_provider(&host.current, error, sizeof(error)) < 0 || host.current.kind != PROVIDER_TERMINAL) return 3;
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
    if (argc >= 2 && strcmp(argv[1], "restore") == 0) {
        if (parse_format(argc, argv, 2, &format) < 0) goto invalid;
        return restore_provider(format);
    }
    if (argc >= 3 && strcmp(argv[1], "swipe") == 0) {
        if (parse_format(argc, argv, 3, &format) < 0) goto invalid;
        return swipe(argv[2], format);
    }
invalid:
    usage(stderr);
    return 2;
}
