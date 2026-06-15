#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <fcntl.h>

#define PORT 8080
#define BUF_SIZE 8192
#define CACHE_CAPACITY 10
#define CACHE_ITEM_MAX 65536

// ---------- LRU Cache ----------
typedef struct CacheNode {
    char path[256];
    char *data;
    size_t size;
    struct CacheNode *prev, *next;
} CacheNode;

typedef struct {
    CacheNode *head, *tail; // head = most recently used, tail = least recently used
    int count;
    pthread_mutex_t lock;

    // Stats
    long hits;
    long misses;
} LRUCache;

LRUCache cache = {NULL, NULL, 0, PTHREAD_MUTEX_INITIALIZER, 0, 0};

void lru_remove(CacheNode *node) {
    if (node->prev) node->prev->next = node->next;
    else cache.head = node->next;

    if (node->next) node->next->prev = node->prev;
    else cache.tail = node->prev;
}

void lru_push_front(CacheNode *node) {
    node->prev = NULL;
    node->next = cache.head;
    if (cache.head) cache.head->prev = node;
    cache.head = node;
    if (!cache.tail) cache.tail = node;
}

// Returns malloc'd copy of cached data, or NULL if miss. Sets *size on hit.
char *cache_get(const char *path, size_t *size) {
    pthread_mutex_lock(&cache.lock);
    CacheNode *cur = cache.head;
    while (cur) {
        if (strcmp(cur->path, path) == 0) {
            lru_remove(cur);
            lru_push_front(cur);
            char *copy = malloc(cur->size);
            memcpy(copy, cur->data, cur->size);
            *size = cur->size;
            cache.hits++;
            pthread_mutex_unlock(&cache.lock);
            return copy;
        }
        cur = cur->next;
    }
    cache.misses++;
    pthread_mutex_unlock(&cache.lock);
    return NULL;
}

void cache_put(const char *path, const char *data, size_t size) {
    if (size > CACHE_ITEM_MAX) return; // don't cache very large files

    pthread_mutex_lock(&cache.lock);

    // If already present, just refresh its position
    CacheNode *cur = cache.head;
    while (cur) {
        if (strcmp(cur->path, path) == 0) {
            lru_remove(cur);
            lru_push_front(cur);
            pthread_mutex_unlock(&cache.lock);
            return;
        }
        cur = cur->next;
    }

    // Evict least-recently-used if at capacity
    if (cache.count >= CACHE_CAPACITY) {
        CacheNode *victim = cache.tail;
        lru_remove(victim);
        free(victim->data);
        free(victim);
        cache.count--;
    }

    CacheNode *node = malloc(sizeof(CacheNode));
    strncpy(node->path, path, sizeof(node->path) - 1);
    node->path[sizeof(node->path) - 1] = '\0';
    node->data = malloc(size);
    memcpy(node->data, data, size);
    node->size = size;
    lru_push_front(node);
    cache.count++;

    pthread_mutex_unlock(&cache.lock);
}

void cache_get_stats(long *hits, long *misses, int *count) {
    pthread_mutex_lock(&cache.lock);
    *hits = cache.hits;
    *misses = cache.misses;
    *count = cache.count;
    pthread_mutex_unlock(&cache.lock);
}

// ---------- HTTP helpers ----------
const char *get_content_type(const char *path) {
    if (strstr(path, ".html")) return "text/html";
    if (strstr(path, ".css")) return "text/css";
    if (strstr(path, ".js")) return "application/javascript";
    if (strstr(path, ".png")) return "image/png";
    if (strstr(path, ".jpg") || strstr(path, ".jpeg")) return "image/jpeg";
    if (strstr(path, ".json")) return "application/json";
    return "text/plain";
}

void send_response(int fd, const char *status, const char *content_type,
                    const char *body, size_t body_len, int from_cache) {
    char header[512];
    int header_len = snprintf(header, sizeof(header),
        "HTTP/1.1 %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "X-Cache: %s\r\n"
        "Connection: close\r\n"
        "\r\n",
        status, content_type, body_len, from_cache ? "HIT" : "MISS");

    send(fd, header, header_len, 0);
    if (body_len > 0) send(fd, body, body_len, 0);
}

// ---------- Request handling ----------
void *handle_client(void *arg) {
    int client_fd = *(int *)arg;
    free(arg);

    char buf[BUF_SIZE];
    int n = recv(client_fd, buf, BUF_SIZE - 1, 0);
    if (n <= 0) { close(client_fd); return NULL; }
    buf[n] = '\0';

    // --- Parse request line: "GET /path HTTP/1.1" ---
    char method[8], path[256], version[16];
    if (sscanf(buf, "%7s %255s %15s", method, path, version) != 3) {
        close(client_fd);
        return NULL;
    }

    printf("[REQ] %s %s\n", method, path);

    if (strcmp(method, "GET") != 0) {
        const char *msg = "501 Not Implemented: only GET supported";
        send_response(client_fd, "501 Not Implemented", "text/plain", msg, strlen(msg), 0);
        close(client_fd);
        return NULL;
    }

    // --- Special stats endpoint ---
    if (strcmp(path, "/stats") == 0) {
        long hits, misses;
        int count;
        cache_get_stats(&hits, &misses, &count);

        char json[256];
        int len = snprintf(json, sizeof(json),
            "{\"cache_hits\": %ld, \"cache_misses\": %ld, \"cached_items\": %d, \"capacity\": %d}",
            hits, misses, count, CACHE_CAPACITY);

        send_response(client_fd, "200 OK", "application/json", json, len, 0);
        close(client_fd);
        return NULL;
    }

    // Map "/" to "/index.html"
    char fs_path[300] = "./www";
    if (strcmp(path, "/") == 0)
        strcat(fs_path, "/index.html");
    else
        strcat(fs_path, path);

    // --- Check LRU cache first ---
    size_t size;
    char *cached = cache_get(fs_path, &size);
    if (cached) {
        printf("[CACHE HIT] %s\n", fs_path);
        send_response(client_fd, "200 OK", get_content_type(fs_path), cached, size, 1);
        free(cached);
        close(client_fd);
        return NULL;
    }

    // --- Cache miss: read from disk ---
    int fd = open(fs_path, O_RDONLY);
    if (fd < 0) {
        const char *msg = "<h1>404 Not Found</h1>";
        send_response(client_fd, "404 Not Found", "text/html", msg, strlen(msg), 0);
        close(client_fd);
        return NULL;
    }

    struct stat st;
    fstat(fd, &st);
    size_t file_size = st.st_size;
    char *file_data = malloc(file_size);
    ssize_t total_read = 0, r;
    while (total_read < (ssize_t)file_size &&
           (r = read(fd, file_data + total_read, file_size - total_read)) > 0)
        total_read += r;
    close(fd);

    printf("[CACHE MISS] %s (%zu bytes)\n", fs_path, file_size);
    send_response(client_fd, "200 OK", get_content_type(fs_path), file_data, file_size, 0);

    cache_put(fs_path, file_data, file_size);
    free(file_data);
    close(client_fd);
    return NULL;
}

int main() {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(PORT);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind failed");
        exit(1);
    }

    listen(server_fd, 50);
    printf("HTTP server running on http://localhost:%d\n", PORT);
    printf("Serving files from ./www  |  LRU cache capacity = %d items\n", CACHE_CAPACITY);
    printf("Try: curl -i http://localhost:%d/\n", PORT);
    printf("Stats: curl http://localhost:%d/stats\n\n", PORT);

    while (1) {
        int *client_fd = malloc(sizeof(int));
        struct sockaddr_in client_addr;
        socklen_t len = sizeof(client_addr);
        *client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &len);
        if (*client_fd < 0) { free(client_fd); continue; }

        pthread_t tid;
        pthread_create(&tid, NULL, handle_client, client_fd);
        pthread_detach(tid);
    }
}
