// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include <synapse/core.h>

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
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define SURFACE_VERSION "0.1.0-alpha.3"
#define CONFIG_LIMIT (64U * 1024U)
#define OUTPUT_LIMIT (1024U * 1024U)
#define ARG_MAX_COUNT 8
#define ARG_MAX_SIZE 512
#define ID_MAX_SIZE 64
#define CLASS_MAX_SIZE 128

#ifndef SURFACE_DATADIR
#define SURFACE_DATADIR "/usr/share/synapse-surface"
#endif

typedef enum { FORMAT_TEXT, FORMAT_JSON } output_format;

typedef struct {
    char id[ID_MAX_SIZE + 1];
    char desktop_id[ID_MAX_SIZE + 1];
    char window_class[CLASS_MAX_SIZE + 1];
    char arguments[ARG_MAX_COUNT][ARG_MAX_SIZE + 1];
    char *argv[ARG_MAX_COUNT + 1];
    size_t argc;
} provider;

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

static int copy_json_string(json_object *root, const char *key, char *out, size_t size,
                            bool (*validator)(const char *, size_t), size_t maximum) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(root, key, &value) || !json_object_is_type(value, json_type_string)) return -1;
    const char *text = json_object_get_string(value);
    if (!text || (validator && !validator(text, maximum)) || snprintf(out, size, "%s", text) >= (int)size) return -1;
    return 0;
}

static const char *config_path(void) {
    const char *override = getenv("SYNAPSE_SURFACE_PROVIDER");
    return override && *override ? override : SURFACE_DATADIR "/provider.json";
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
    while (parsed < size && (text[parsed] == ' ' || text[parsed] == '\t' || text[parsed] == '\r' || text[parsed] == '\n')) parsed++;
    free(text);
    json_tokener_free(tokener);
    if (!root || parse_error != json_tokener_success || parsed != size || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        snprintf(error, error_size, "invalid provider JSON");
        return -1;
    }
    json_object *schema = NULL;
    json_object *arguments = NULL;
    int result = -1;
    if (!json_object_object_get_ex(root, "schema", &schema) || !json_object_is_type(schema, json_type_string) ||
        strcmp(json_object_get_string(schema), "synapse.surface.provider/v1") != 0 ||
        copy_json_string(root, "id", out->id, sizeof(out->id), safe_token, ID_MAX_SIZE) < 0 ||
        copy_json_string(root, "desktopId", out->desktop_id, sizeof(out->desktop_id), safe_token, ID_MAX_SIZE) < 0 ||
        copy_json_string(root, "windowClass", out->window_class, sizeof(out->window_class), safe_token, CLASS_MAX_SIZE) < 0 ||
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

static int runtime_paths(char *root, size_t root_size, char *state, size_t state_size, char *lock, size_t lock_size) {
    const char *override = getenv("SYNAPSE_SURFACE_RUNTIME_DIR");
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (override && *override) {
        if (override[0] != '/' || snprintf(root, root_size, "%s", override) >= (int)root_size) return -1;
    } else {
        if (!runtime || runtime[0] != '/' || snprintf(root, root_size, "%s/synapse-surface", runtime) >= (int)root_size) return -1;
    }
    if (synapse_mkdir_p(root, 0700) < 0 || chmod(root, 0700) < 0) return -1;
    if (snprintf(state, state_size, "%s/state", root) >= (int)state_size ||
        snprintf(lock, lock_size, "%s/lock", root) >= (int)lock_size) return -1;
    return 0;
}

static void read_state(const char *path, char out[8]) {
    snprintf(out, 8, "hidden");
    size_t size = 0;
    char *text = synapse_read_file(path, 32, &size);
    if (!text) return;
    while (size && (text[size - 1] == '\n' || text[size - 1] == '\r')) text[--size] = '\0';
    if (strcmp(text, "hidden") == 0 || strcmp(text, "half") == 0 || strcmp(text, "full") == 0)
        snprintf(out, 8, "%s", text);
    free(text);
}

static int write_state(const char *path, const char *state) {
    char text[16];
    int length = snprintf(text, sizeof(text), "%s\n", state);
    return length > 0 ? synapse_atomic_write(path, text, (size_t)length, 0600) : -1;
}

static int find_executable(const char *name, char *out, size_t size) {
    if (strchr(name, '/')) {
        return access(name, X_OK) == 0 && snprintf(out, size, "%s", name) < (int)size ? 0 : -1;
    }
    const char *path = getenv("PATH");
    if (!path) return -1;
    char *copy = strdup(path);
    if (!copy) return -1;
    int result = -1;
    char *save = NULL;
    for (char *part = strtok_r(copy, ":", &save); part; part = strtok_r(NULL, ":", &save)) {
        if (snprintf(out, size, "%s/%s", part, name) < (int)size && access(out, X_OK) == 0) { result = 0; break; }
    }
    free(copy);
    return result;
}

static int run_wait(char *const argv[]) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int hyprctl_dispatch(const char *dispatcher, const char *argument) {
    const char *setting = getenv("SYNAPSE_SURFACE_HYPRCTL");
    char executable[SYNAPSE_PATH_MAX];
    if (setting && strcmp(setting, "none") == 0) return -1;
    if (find_executable(setting && *setting ? setting : "hyprctl", executable, sizeof(executable)) < 0) return -1;
    char *argv[] = {executable, "dispatch", (char *)dispatcher, (char *)argument, NULL};
    return run_wait(argv);
}

static char *capture_hyprctl_json(const char *object) {
    const char *setting = getenv("SYNAPSE_SURFACE_HYPRCTL");
    char executable[SYNAPSE_PATH_MAX];
    if (setting && strcmp(setting, "none") == 0) return NULL;
    if (find_executable(setting && *setting ? setting : "hyprctl", executable, sizeof(executable)) < 0) return NULL;
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) return NULL;
    pid_t child = fork();
    if (child < 0) { close(pipefd[0]); close(pipefd[1]); return NULL; }
    if (child == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        int nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (nullfd >= 0) dup2(nullfd, STDERR_FILENO);
        close(pipefd[0]); close(pipefd[1]);
        char *argv[] = {executable, (char *)object, "-j", NULL};
        execv(executable, argv);
        _exit(127);
    }
    close(pipefd[1]);
    char *buffer = malloc(OUTPUT_LIMIT + 1);
    if (!buffer) { close(pipefd[0]); kill(child, SIGKILL); waitpid(child, NULL, 0); return NULL; }
    size_t used = 0;
    while (used < OUTPUT_LIMIT) {
        ssize_t got = read(pipefd[0], buffer + used, OUTPUT_LIMIT - used);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        used += (size_t)got;
    }
    char extra;
    bool overflow = used == OUTPUT_LIMIT && read(pipefd[0], &extra, 1) > 0;
    close(pipefd[0]);
    int status = 0;
    while (waitpid(child, &status, 0) < 0) if (errno != EINTR) break;
    if (overflow || !WIFEXITED(status) || WEXITSTATUS(status) != 0) { free(buffer); return NULL; }
    buffer[used] = '\0';
    return buffer;
}

static bool provider_window(const provider *current, char *workspace, size_t workspace_size,
                            bool *floating, int *monitor) {
    char *text = capture_hyprctl_json("clients");
    if (!text) return false;
    json_object *root = json_tokener_parse(text);
    free(text);
    if (!root || !json_object_is_type(root, json_type_array)) { if (root) json_object_put(root); return false; }
    bool found = false;
    size_t count = json_object_array_length(root);
    for (size_t i = 0; i < count && !found; i++) {
        json_object *window = json_object_array_get_idx(root, i);
        json_object *class_value = NULL;
        if (!window || !json_object_object_get_ex(window, "class", &class_value) ||
            !json_object_is_type(class_value, json_type_string) ||
            strcmp(json_object_get_string(class_value), current->window_class) != 0) continue;
        found = true;
        if (floating) {
            json_object *value = NULL;
            *floating = json_object_object_get_ex(window, "floating", &value) && json_object_get_boolean(value);
        }
        if (monitor) {
            json_object *value = NULL;
            *monitor = json_object_object_get_ex(window, "monitor", &value) ? json_object_get_int(value) : -1;
        }
        if (workspace && workspace_size) {
            json_object *workspace_object = NULL;
            json_object *name = NULL;
            if (json_object_object_get_ex(window, "workspace", &workspace_object) &&
                json_object_is_type(workspace_object, json_type_object) &&
                json_object_object_get_ex(workspace_object, "name", &name) && json_object_is_type(name, json_type_string))
                snprintf(workspace, workspace_size, "%s", json_object_get_string(name));
        }
    }
    json_object_put(root);
    return found;
}

static int monitor_geometry(int monitor_id, int *x, int *y, int *width, int *height) {
    char *text = capture_hyprctl_json("monitors");
    if (!text) return -1;
    json_object *root = json_tokener_parse(text);
    free(text);
    if (!root || !json_object_is_type(root, json_type_array)) { if (root) json_object_put(root); return -1; }
    int result = -1;
    size_t count = json_object_array_length(root);
    for (size_t i = 0; i < count; i++) {
        json_object *item = json_object_array_get_idx(root, i);
        json_object *id = NULL, *jx = NULL, *jy = NULL, *jw = NULL, *jh = NULL, *scale = NULL, *transform = NULL;
        if (!item || !json_object_object_get_ex(item, "id", &id) || json_object_get_int(id) != monitor_id ||
            !json_object_object_get_ex(item, "x", &jx) || !json_object_object_get_ex(item, "y", &jy) ||
            !json_object_object_get_ex(item, "width", &jw) || !json_object_object_get_ex(item, "height", &jh) ||
            !json_object_object_get_ex(item, "scale", &scale)) continue;
        double divisor = json_object_get_double(scale);
        if (divisor <= 0.0) continue;
        int raw_width = json_object_get_int(jw);
        int raw_height = json_object_get_int(jh);
        int transform_value = json_object_object_get_ex(item, "transform", &transform) ? json_object_get_int(transform) : 0;
        if (transform_value % 2) { int temporary = raw_width; raw_width = raw_height; raw_height = temporary; }
        *x = json_object_get_int(jx);
        *y = json_object_get_int(jy);
        *width = (int)(raw_width / divisor + 0.5);
        *height = (int)(raw_height / divisor + 0.5);
        result = *width > 0 && *height > 1 ? 0 : -1;
        break;
    }
    json_object_put(root);
    return result;
}

static int launch_provider(const provider *current) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        if (setsid() < 0) _exit(125);
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO); dup2(nullfd, STDOUT_FILENO); dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        execv(current->argv[0], current->argv);
        _exit(127);
    }
    return 0;
}

static void selector_for(const provider *current, char *out, size_t size) {
    char escaped[CLASS_MAX_SIZE * 2 + 1];
    size_t used = 0;
    for (const char *p = current->window_class; *p && used + 2 < sizeof(escaped); p++) {
        if (*p == '.') escaped[used++] = '\\';
        escaped[used++] = *p;
    }
    escaped[used] = '\0';
    snprintf(out, size, "class:^(%s)$", escaped);
}

static int ensure_provider(const provider *current) {
    char workspace[128] = "";
    if (!provider_window(current, workspace, sizeof(workspace), NULL, NULL)) {
        if (launch_provider(current) < 0) return -1;
        for (int i = 0; i < 60; i++) {
            usleep(50000);
            if (provider_window(current, workspace, sizeof(workspace), NULL, NULL)) break;
        }
        if (!provider_window(current, workspace, sizeof(workspace), NULL, NULL)) return -1;
    }
    if (strcmp(workspace, "special:synapse-drawer") != 0) {
        char selector[CLASS_MAX_SIZE * 2 + 32];
        char argument[sizeof(selector) + 64];
        selector_for(current, selector, sizeof(selector));
        if (snprintf(argument, sizeof(argument), "special:synapse-drawer,%s", selector) >= (int)sizeof(argument) ||
            hyprctl_dispatch("movetoworkspacesilent", argument) < 0) return -1;
    }
    return 0;
}

static int apply_half_geometry(const provider *current, const char *selector) {
    bool floating = false;
    int monitor = -1;
    if (!provider_window(current, NULL, 0, &floating, &monitor)) return -1;
    if (hyprctl_dispatch("focuswindow", selector) < 0) return -1;
    if (!floating && hyprctl_dispatch("togglefloating", selector) < 0) return -1;
    int x = 0, y = 0, width = 0, height = 0;
    if (monitor_geometry(monitor, &x, &y, &width, &height) < 0) return -1;
    char size[96];
    char position[96];
    if (snprintf(size, sizeof(size), "exact %d %d", width, height / 2) >= (int)sizeof(size) ||
        snprintf(position, sizeof(position), "exact %d %d", x, y) >= (int)sizeof(position)) return -1;
    return hyprctl_dispatch("resizeactive", size) == 0 && hyprctl_dispatch("moveactive", position) == 0 ? 0 : -1;
}

static bool overview(void) {
    char executable[SYNAPSE_PATH_MAX];
    if (find_executable("synapse-workspaces", executable, sizeof(executable)) < 0) return false;
    char *argv[] = {executable, "overview", "show", NULL};
    return run_wait(argv) == 0;
}

static void print_status(output_format format, const provider *current, const char *state, const char *action, bool overview_available) {
    if (format == FORMAT_JSON) {
        fputs("{\"schema\":\"synapse.surface/v1\",\"provider\":", stdout); synapse_json_string(stdout, current->id);
        fputs(",\"desktopId\":", stdout); synapse_json_string(stdout, current->desktop_id);
        fputs(",\"state\":", stdout); synapse_json_string(stdout, state);
        fputs(",\"action\":", stdout); synapse_json_string(stdout, action ? action : "status");
        printf(",\"overviewAvailable\":%s}\n", overview_available ? "true" : "false");
    } else {
        printf("Synapse surface: provider=%s state=%s action=%s\n", current->id, state, action ? action : "status");
    }
}

static int swipe(const char *direction, output_format format) {
    if (strcmp(direction, "down") != 0 && strcmp(direction, "up") != 0) return 2;
    provider current;
    char error[192];
    if (load_provider(&current, error, sizeof(error)) < 0) { fprintf(stderr, "synapse-surface: %s\n", error); return 3; }
    char root[SYNAPSE_PATH_MAX], state_path[SYNAPSE_PATH_MAX], lock_path[SYNAPSE_PATH_MAX];
    if (runtime_paths(root, sizeof(root), state_path, sizeof(state_path), lock_path, sizeof(lock_path)) < 0) return 3;
    int lockfd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lockfd < 0 || flock(lockfd, LOCK_EX) < 0) { if (lockfd >= 0) close(lockfd); return 3; }
    char state[8];
    read_state(state_path, state);
    if (strcmp(state, "hidden") != 0 && !provider_window(&current, NULL, 0, NULL, NULL)) snprintf(state, sizeof(state), "hidden");
    const char *action = "none";
    bool overview_available = false;
    int result = 0;
    char selector[CLASS_MAX_SIZE * 2 + 32];
    selector_for(&current, selector, sizeof(selector));
    if (strcmp(direction, "down") == 0 && strcmp(state, "hidden") == 0) {
        if (ensure_provider(&current) < 0 || hyprctl_dispatch("togglespecialworkspace", "synapse-drawer") < 0 ||
            apply_half_geometry(&current, selector) < 0) result = 4;
        else { snprintf(state, sizeof(state), "half"); action = "show-half"; }
    } else if (strcmp(direction, "down") == 0 && strcmp(state, "half") == 0) {
        (void)hyprctl_dispatch("focuswindow", selector);
        if (hyprctl_dispatch("fullscreen", "1") < 0) result = 4;
        else { snprintf(state, sizeof(state), "full"); action = "expand-full"; }
    } else if (strcmp(direction, "up") == 0 && strcmp(state, "hidden") != 0) {
        (void)hyprctl_dispatch("focuswindow", selector);
        if (strcmp(state, "full") == 0) (void)hyprctl_dispatch("fullscreen", "0");
        if (hyprctl_dispatch("togglespecialworkspace", "synapse-drawer") < 0) result = 4;
        else { snprintf(state, sizeof(state), "hidden"); action = "hide"; }
    } else if (strcmp(direction, "up") == 0) {
        overview_available = overview();
        action = overview_available ? "overview" : "overview-unavailable";
    }
    if (result == 0 && write_state(state_path, state) < 0) result = 3;
    print_status(format, &current, state, action, overview_available);
    flock(lockfd, LOCK_UN); close(lockfd);
    return result;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) { printf("synapse-surface %s\n", SURFACE_VERSION); return 0; }
    output_format format;
    if (argc >= 2 && strcmp(argv[1], "status") == 0) {
        if (parse_format(argc, argv, 2, &format) < 0) goto invalid;
        provider current; char error[192];
        if (load_provider(&current, error, sizeof(error)) < 0) { fprintf(stderr, "synapse-surface: %s\n", error); return 3; }
        char root[SYNAPSE_PATH_MAX], state_path[SYNAPSE_PATH_MAX], lock_path[SYNAPSE_PATH_MAX], state[8];
        if (runtime_paths(root, sizeof(root), state_path, sizeof(state_path), lock_path, sizeof(lock_path)) < 0) return 3;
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
