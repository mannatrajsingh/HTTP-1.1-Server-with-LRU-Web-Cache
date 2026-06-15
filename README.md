# HTTP/1.1 Server with LRU Web Cache

A multithreaded HTTP/1.1 server written in C from scratch using raw POSIX
sockets, with a custom doubly-linked-list LRU cache layer for serving
repeated file requests from memory.

## Features

- Raw TCP socket server (no libraries beyond pthreads/POSIX)
- Manual HTTP/1.1 request line parsing (`GET /path HTTP/1.1`)
- One thread per client connection (`pthread_create` + `pthread_detach`)
- Content-type detection (html, css, js, png, jpg, json, plain text)
- Custom LRU cache (doubly linked list, mutex-protected, configurable capacity)
- `X-Cache: HIT` / `X-Cache: MISS` response header on every request
- `/stats` endpoint returning JSON cache hit/miss counters
- Basic 404 and 501 (non-GET methods) handling
- Per-request logging to stdout

## Project Structure

```
http-lru-cache-server/
├── server.c        # Main server source (everything is in this one file)
├── Makefile         # Build configuration
├── www/             # Files served by the server
│   ├── index.html
│   └── style.css
└── README.md
```

## Requirements

- Linux or macOS (uses POSIX sockets + pthreads)
- `gcc` and `make`
- `curl` for testing (optional)

On Windows, use WSL (Windows Subsystem for Linux).

## Build

```bash
make
```

This runs:
```bash
gcc -Wall -Wextra -O2 -o server server.c -lpthread
```

## Run

```bash
./server
```

or

```bash
make run
```

You should see:

```
HTTP server running on http://localhost:8080
Serving files from ./www  |  LRU cache capacity = 10 items
Try: curl -i http://localhost:8080/
Stats: curl http://localhost:8080/stats
```

Leave this running in one terminal. Open a second terminal for testing.

## Testing

### 1. Basic request (first time = cache MISS)

```bash
curl -i http://localhost:8080/
```

Look for the header:
```
X-Cache: MISS
```

### 2. Repeat the same request (cache HIT)

```bash
curl -i http://localhost:8080/
```

Now you'll see:
```
X-Cache: HIT
```

### 3. Request the CSS file

```bash
curl -i http://localhost:8080/style.css
```

### 4. Check cache statistics

```bash
curl http://localhost:8080/stats
```

Example output:
```json
{"cache_hits": 1, "cache_misses": 2, "cached_items": 2, "capacity": 10}
```

### 5. 404 handling

```bash
curl -i http://localhost:8080/doesnotexist.html
```

### 6. Open in a browser

Visit `http://localhost:8080/` in any browser — it serves a real HTML page
with linked CSS.

## How the LRU Cache Works

- Implemented as a doubly linked list: `head` = most recently used,
  `tail` = least recently used.
- `cache_get(path)`:
  - On hit, moves the node to the front (most recently used) and returns
    a copy of the cached bytes.
  - On miss, returns `NULL`.
- `cache_put(path, data, size)`:
  - If the cache is at capacity (`CACHE_CAPACITY`, default 10), evicts the
    tail (least recently used) node before inserting the new one.
  - Files larger than `CACHE_ITEM_MAX` (default 64KB) are not cached, to
    avoid one huge file evicting everything else.
- All cache operations are protected by a single `pthread_mutex_t` since
  multiple client threads can read/write the cache concurrently.

## Configuration

Edit the `#define` constants at the top of `server.c`:

| Constant            | Default | Meaning                                  |
|---------------------|---------|-------------------------------------------|
| `PORT`              | 8080    | Port the server listens on                |
| `CACHE_CAPACITY`    | 10      | Max number of files held in cache         |
| `CACHE_ITEM_MAX`    | 65536   | Max file size (bytes) eligible for caching|

Rebuild with `make` after changing these.

## Adding Your Own Files

Drop any static file into `www/` and request it by path:

```bash
echo '{"hello": "world"}' > www/data.json
curl -i http://localhost:8080/data.json
```

## Benchmarking (optional, for resume metrics)

Use Apache Bench to measure latency differences between cache hits and misses:

```bash
# Install (Debian/Ubuntu)
sudo apt install apache2-utils

# Warm the cache with one request, then benchmark
curl -s http://localhost:8080/index.html > /dev/null
ab -n 1000 -c 10 http://localhost:8080/index.html
```

Compare against a cold endpoint by temporarily lowering `CACHE_CAPACITY`
to 0 (effectively disabling caching) and rebuilding, then re-run the
benchmark to get a real before/after latency number.


## Cleaning Build Artifacts

```bash
make clean
```
