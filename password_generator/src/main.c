#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define REQUEST_BUFFER_SIZE 32768
#define MAX_PASSWORD_LENGTH 128

static volatile sig_atomic_t keep_running = 1;
static int random_fd = -1;

static void handle_signal(int signal_number) {
    (void) signal_number;
    keep_running = 0;
}

static const char *status_text(int status_code) {
    switch (status_code) {
        case 200:
            return "OK";
        case 400:
            return "Bad Request";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 500:
            return "Internal Server Error";
        default:
            return "OK";
    }
}

static bool send_all(int client_fd, const char *buffer, size_t length) {
    size_t sent_total = 0;

    while (sent_total < length) {
        ssize_t sent_now = send(client_fd, buffer + sent_total, length - sent_total, 0);

        if (sent_now < 0) {
            if (errno == EINTR) {
                continue;
            }

            return false;
        }

        sent_total += (size_t) sent_now;
    }

    return true;
}

static void send_response(int client_fd, int status_code, const char *content_type, const char *body, size_t body_length) {
    char header[512];
    int header_length = snprintf(
        header,
        sizeof(header),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "\r\n",
        status_code,
        status_text(status_code),
        content_type,
        body_length
    );

    if (header_length < 0) {
        return;
    }

    send_all(client_fd, header, (size_t) header_length);

    if (body_length > 0) {
        send_all(client_fd, body, body_length);
    }
}

static void send_json_message(int client_fd, int status_code, const char *password, bool saved, const char *message);

static void send_not_found(int client_fd) {
    const char *body =
        "<!DOCTYPE html><html><body style=\"font-family:sans-serif;padding:2rem;\">"
        "<h1>404</h1><p>Page not found.</p></body></html>";
    send_response(client_fd, 404, "text/html; charset=utf-8", body, strlen(body));
}

static void send_method_not_allowed(int client_fd) {
    const char *body = "Method not allowed.";
    send_response(client_fd, 405, "text/plain; charset=utf-8", body, strlen(body));
}

static void send_internal_error(int client_fd) {
    const char *body = "Internal server error.";
    send_response(client_fd, 500, "text/plain; charset=utf-8", body, strlen(body));
}

static size_t parse_content_length(const char *request_text) {
    const char *cursor = request_text;

    while ((cursor = strstr(cursor, "\r\n")) != NULL) {
        cursor += 2;

        if (*cursor == '\r' || *cursor == '\n' || *cursor == '\0') {
            break;
        }

        if (strncasecmp(cursor, "Content-Length:", 15) == 0) {
            cursor += 15;

            while (*cursor == ' ' || *cursor == '\t') {
                cursor++;
            }

            return (size_t) strtoul(cursor, NULL, 10);
        }
    }

    return 0;
}

static bool read_random_bytes(void *buffer, size_t length) {
    size_t total_read = 0;
    unsigned char *bytes = (unsigned char *) buffer;

    while (total_read < length) {
        ssize_t current_read = read(random_fd, bytes + total_read, length - total_read);

        if (current_read < 0) {
            if (errno == EINTR) {
                continue;
            }

            return false;
        }

        if (current_read == 0) {
            return false;
        }

        total_read += (size_t) current_read;
    }

    return true;
}

static size_t random_index(size_t upper_bound) {
    uint32_t value;
    uint32_t limit;

    if (upper_bound <= 1) {
        return 0;
    }

    limit = UINT32_MAX - (UINT32_MAX % (uint32_t) upper_bound);

    do {
        if (!read_random_bytes(&value, sizeof(value))) {
            return 0;
        }
    } while (value >= limit);

    return (size_t) (value % upper_bound);
}

static void trim_whitespace(char *text) {
    char *start = text;
    size_t length;

    while (*start != '\0' && isspace((unsigned char) *start)) {
        start++;
    }

    if (start != text) {
        memmove(text, start, strlen(start) + 1);
    }

    length = strlen(text);

    while (length > 0 && isspace((unsigned char) text[length - 1])) {
        text[length - 1] = '\0';
        length--;
    }
}

static void url_decode(const char *source, size_t source_length, char *destination, size_t destination_size) {
    size_t source_index = 0;
    size_t destination_index = 0;

    if (destination_size == 0) {
        return;
    }

    while (source_index < source_length && destination_index + 1 < destination_size) {
        char current = source[source_index];

        if (current == '+') {
            destination[destination_index++] = ' ';
            source_index++;
            continue;
        }

        if (current == '%' && source_index + 2 < source_length &&
            isxdigit((unsigned char) source[source_index + 1]) &&
            isxdigit((unsigned char) source[source_index + 2])) {
            char hex[3];

            hex[0] = source[source_index + 1];
            hex[1] = source[source_index + 2];
            hex[2] = '\0';
            destination[destination_index++] = (char) strtol(hex, NULL, 16);
            source_index += 3;
            continue;
        }

        destination[destination_index++] = current;
        source_index++;
    }

    destination[destination_index] = '\0';
}

static bool get_form_value(const char *body, const char *key, char *output, size_t output_size) {
    size_t key_length = strlen(key);
    const char *cursor = body;

    if (output_size > 0) {
        output[0] = '\0';
    }

    while (cursor != NULL && *cursor != '\0') {
        const char *segment_end = strchr(cursor, '&');
        const char *separator;

        if (segment_end == NULL) {
            segment_end = cursor + strlen(cursor);
        }

        separator = memchr(cursor, '=', (size_t) (segment_end - cursor));

        if (separator != NULL &&
            (size_t) (separator - cursor) == key_length &&
            strncmp(cursor, key, key_length) == 0) {
            url_decode(separator + 1, (size_t) (segment_end - separator - 1), output, output_size);
            return true;
        }

        if (*segment_end == '\0') {
            break;
        }

        cursor = segment_end + 1;
    }

    return false;
}

static bool parse_bool_value(const char *body, const char *key) {
    char value[16];

    if (!get_form_value(body, key, value, sizeof(value))) {
        return false;
    }

    return strcmp(value, "1") == 0 || strcasecmp(value, "true") == 0 || strcasecmp(value, "on") == 0;
}

static void json_escape(const char *source, char *destination, size_t destination_size) {
    size_t destination_index = 0;

    if (destination_size == 0) {
        return;
    }

    while (*source != '\0' && destination_index + 1 < destination_size) {
        char escape_buffer[7];
        const char *replacement = NULL;
        size_t replacement_length = 0;

        switch (*source) {
            case '\\':
                replacement = "\\\\";
                break;
            case '"':
                replacement = "\\\"";
                break;
            case '\n':
                replacement = "\\n";
                break;
            case '\r':
                replacement = "\\r";
                break;
            case '\t':
                replacement = "\\t";
                break;
            default:
                if ((unsigned char) *source < 0x20) {
                    snprintf(escape_buffer, sizeof(escape_buffer), "\\u%04x", (unsigned char) *source);
                    replacement = escape_buffer;
                }
                break;
        }

        if (replacement != NULL) {
            replacement_length = strlen(replacement);

            if (destination_index + replacement_length >= destination_size) {
                break;
            }

            memcpy(destination + destination_index, replacement, replacement_length);
            destination_index += replacement_length;
        } else {
            destination[destination_index++] = *source;
        }

        source++;
    }

    destination[destination_index] = '\0';
}

static bool generate_password(
    size_t length,
    bool include_lowercase,
    bool include_uppercase,
    bool include_numbers,
    bool include_symbols,
    char *output,
    size_t output_size,
    char *error_message,
    size_t error_size
) {
    static const char lowercase[] = "abcdefghijklmnopqrstuvwxyz";
    static const char uppercase[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const char numbers[] = "0123456789";
    static const char symbols[] = "!@#$%^&*()-_=+[]{};:,.<>?/";

    const char *groups[4];
    size_t group_lengths[4];
    size_t group_count = 0;
    char pool[128];
    size_t pool_length = 0;
    size_t index;

    if (length == 0 || length > MAX_PASSWORD_LENGTH) {
        snprintf(error_message, error_size, "Password length must be between 1 and %d.", MAX_PASSWORD_LENGTH);
        return false;
    }

    if (output_size < length + 1) {
        snprintf(error_message, error_size, "Output buffer is too small.");
        return false;
    }

    if (include_lowercase) {
        groups[group_count] = lowercase;
        group_lengths[group_count] = strlen(lowercase);
        group_count++;
    }

    if (include_uppercase) {
        groups[group_count] = uppercase;
        group_lengths[group_count] = strlen(uppercase);
        group_count++;
    }

    if (include_numbers) {
        groups[group_count] = numbers;
        group_lengths[group_count] = strlen(numbers);
        group_count++;
    }

    if (include_symbols) {
        groups[group_count] = symbols;
        group_lengths[group_count] = strlen(symbols);
        group_count++;
    }

    if (group_count == 0) {
        snprintf(error_message, error_size, "Select at least one character type.");
        return false;
    }

    if (length < group_count) {
        snprintf(error_message, error_size, "Length must be at least %zu to include every selected character type.", group_count);
        return false;
    }

    for (index = 0; index < group_count; index++) {
        memcpy(pool + pool_length, groups[index], group_lengths[index]);
        pool_length += group_lengths[index];
        output[index] = groups[index][random_index(group_lengths[index])];
    }

    for (index = group_count; index < length; index++) {
        output[index] = pool[random_index(pool_length)];
    }

    for (index = length - 1; index > 0; index--) {
        size_t swap_index = random_index(index + 1);
        char current = output[index];
        output[index] = output[swap_index];
        output[swap_index] = current;
    }

    output[length] = '\0';
    return true;
}

static bool save_password_record(const char *name, const char *password, char *message, size_t message_size) {
    FILE *file;
    time_t now;
    struct tm current_time;
    char timestamp[64];

    if (strchr(name, '\n') != NULL || strchr(name, '\r') != NULL) {
        snprintf(message, message_size, "Password generated, but the save name contains invalid line breaks.");
        return false;
    }

    file = fopen("data/saved_passwords.txt", "a");

    if (file == NULL) {
        snprintf(message, message_size, "Password generated, but saving failed because data/saved_passwords.txt could not be opened.");
        return false;
    }

    now = time(NULL);
    localtime_r(&now, &current_time);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &current_time);

    fprintf(file, "[%s]\n", timestamp);
    fprintf(file, "Name: %s\n", name);
    fprintf(file, "Password: %s\n\n", password);
    fclose(file);

    snprintf(message, message_size, "Password generated and saved as \"%s\" in data/saved_passwords.txt.", name);
    return true;
}

static void send_json_message(int client_fd, int status_code, const char *password, bool saved, const char *message) {
    char escaped_password[512];
    char escaped_message[512];
    char body[1400];

    json_escape(password, escaped_password, sizeof(escaped_password));
    json_escape(message, escaped_message, sizeof(escaped_message));

    snprintf(
        body,
        sizeof(body),
        "{\"password\":\"%s\",\"saved\":%s,\"message\":\"%s\"}",
        escaped_password,
        saved ? "true" : "false",
        escaped_message
    );

    send_response(client_fd, status_code, "application/json; charset=utf-8", body, strlen(body));
}

static bool serve_file(int client_fd, const char *file_path, const char *content_type) {
    FILE *file;
    struct stat file_info;
    char *buffer;
    size_t bytes_read;

    if (stat(file_path, &file_info) != 0 || !S_ISREG(file_info.st_mode)) {
        return false;
    }

    file = fopen(file_path, "rb");

    if (file == NULL) {
        return false;
    }

    buffer = (char *) malloc((size_t) file_info.st_size + 1);

    if (buffer == NULL) {
        fclose(file);
        return false;
    }

    bytes_read = fread(buffer, 1, (size_t) file_info.st_size, file);
    fclose(file);

    if (bytes_read != (size_t) file_info.st_size) {
        free(buffer);
        return false;
    }

    send_response(client_fd, 200, content_type, buffer, bytes_read);
    free(buffer);
    return true;
}

static void handle_generate_request(int client_fd, const char *body) {
    char length_text[16];
    char save_name[128];
    char password[MAX_PASSWORD_LENGTH + 1];
    char message[256];
    char error_message[256];
    char *end_pointer = NULL;
    long requested_length;
    bool include_lowercase;
    bool include_uppercase;
    bool include_numbers;
    bool include_symbols;
    bool saved = false;

    if (!get_form_value(body, "length", length_text, sizeof(length_text))) {
        send_json_message(client_fd, 400, "", false, "Password length is required.");
        return;
    }

    requested_length = strtol(length_text, &end_pointer, 10);

    if (end_pointer == length_text || *end_pointer != '\0' || requested_length < 1 || requested_length > MAX_PASSWORD_LENGTH) {
        send_json_message(client_fd, 400, "", false, "Password length must be between 1 and 128.");
        return;
    }

    include_lowercase = parse_bool_value(body, "include_lowercase");
    include_uppercase = parse_bool_value(body, "include_uppercase");
    include_numbers = parse_bool_value(body, "include_numbers");
    include_symbols = parse_bool_value(body, "include_symbols");

    if (!generate_password(
            (size_t) requested_length,
            include_lowercase,
            include_uppercase,
            include_numbers,
            include_symbols,
            password,
            sizeof(password),
            error_message,
            sizeof(error_message)
        )) {
        send_json_message(client_fd, 400, "", false, error_message);
        return;
    }

    get_form_value(body, "save_name", save_name, sizeof(save_name));
    trim_whitespace(save_name);

    if (save_name[0] != '\0') {
        saved = save_password_record(save_name, password, message, sizeof(message));
    } else {
        snprintf(message, sizeof(message), "Password generated. Add a name if you want it saved locally.");
    }

    send_json_message(client_fd, 200, password, saved, message);
}

static void handle_client(int client_fd) {
    char request_buffer[REQUEST_BUFFER_SIZE];
    char method[8];
    char path[256];
    char *header_end = NULL;
    char *body;
    size_t expected_size = 0;
    size_t total_read = 0;
    struct timeval timeout;

    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    memset(request_buffer, 0, sizeof(request_buffer));

    while (total_read < sizeof(request_buffer) - 1) {
        ssize_t current_read = recv(client_fd, request_buffer + total_read, sizeof(request_buffer) - 1 - total_read, 0);

        if (current_read < 0) {
            if (errno == EINTR) {
                continue;
            }

            return;
        }

        if (current_read == 0) {
            break;
        }

        total_read += (size_t) current_read;
        request_buffer[total_read] = '\0';

        if (header_end == NULL) {
            header_end = strstr(request_buffer, "\r\n\r\n");

            if (header_end != NULL) {
                expected_size = (size_t) (header_end + 4 - request_buffer) + parse_content_length(request_buffer);

                if (total_read >= expected_size) {
                    break;
                }
            }
        } else if (total_read >= expected_size) {
            break;
        }
    }

    if (header_end == NULL) {
        send_internal_error(client_fd);
        return;
    }

    if (sscanf(request_buffer, "%7s %255s", method, path) != 2) {
        send_internal_error(client_fd);
        return;
    }

    {
        char *query_separator = strchr(path, '?');

        if (query_separator != NULL) {
            *query_separator = '\0';
        }
    }

    body = header_end + 4;

    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/") == 0) {
            if (!serve_file(client_fd, "public/index.html", "text/html; charset=utf-8")) {
                send_not_found(client_fd);
            }
            return;
        }

        if (strcmp(path, "/generator") == 0) {
            if (!serve_file(client_fd, "public/generator.html", "text/html; charset=utf-8")) {
                send_not_found(client_fd);
            }
            return;
        }

        if (strcmp(path, "/styles.css") == 0) {
            if (!serve_file(client_fd, "public/styles.css", "text/css; charset=utf-8")) {
                send_not_found(client_fd);
            }
            return;
        }

        if (strcmp(path, "/app.js") == 0) {
            if (!serve_file(client_fd, "public/app.js", "application/javascript; charset=utf-8")) {
                send_not_found(client_fd);
            }
            return;
        }

        send_not_found(client_fd);
        return;
    }

    if (strcmp(method, "POST") == 0) {
        if (strcmp(path, "/api/generate") == 0) {
            handle_generate_request(client_fd, body);
            return;
        }

        send_not_found(client_fd);
        return;
    }

    send_method_not_allowed(client_fd);
}

int main(int argc, char *argv[]) {
    int server_fd;
    int client_fd;
    int option_value = 1;
    int port = 8080;
    struct sockaddr_in server_address;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return EXIT_FAILURE;
    }

    if (argc == 2) {
        char *end_pointer = NULL;
        long parsed_port = strtol(argv[1], &end_pointer, 10);

        if (end_pointer == argv[1] || *end_pointer != '\0' || parsed_port < 1024 || parsed_port > 65535) {
            fprintf(stderr, "Port must be between 1024 and 65535.\n");
            return EXIT_FAILURE;
        }

        port = (int) parsed_port;
    }

    mkdir("data", 0755);

    random_fd = open("/dev/urandom", O_RDONLY);

    if (random_fd < 0) {
        perror("Failed to open /dev/urandom");
        return EXIT_FAILURE;
    }

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    server_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (server_fd < 0) {
        perror("socket");
        close(random_fd);
        return EXIT_FAILURE;
    }

    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &option_value, sizeof(option_value)) < 0) {
        perror("setsockopt");
        close(server_fd);
        close(random_fd);
        return EXIT_FAILURE;
    }

    memset(&server_address, 0, sizeof(server_address));
    server_address.sin_family = AF_INET;
    server_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    server_address.sin_port = htons((uint16_t) port);

    if (bind(server_fd, (struct sockaddr *) &server_address, sizeof(server_address)) < 0) {
        perror("bind");
        close(server_fd);
        close(random_fd);
        return EXIT_FAILURE;
    }

    if (listen(server_fd, 10) < 0) {
        perror("listen");
        close(server_fd);
        close(random_fd);
        return EXIT_FAILURE;
    }

    printf("Password server running at http://127.0.0.1:%d\n", port);
    printf("Press Ctrl+C to stop the server.\n");

    while (keep_running) {
        client_fd = accept(server_fd, NULL, NULL);

        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }

            perror("accept");
            break;
        }

        handle_client(client_fd);
        close(client_fd);
    }

    close(server_fd);
    close(random_fd);
    printf("Server stopped.\n");
    return EXIT_SUCCESS;
}
