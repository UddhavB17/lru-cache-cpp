# C++17 LRU Cache

A complete command-line LRU cache implementation written with only the C++17
standard library.

## Features

- O(1) average `get`, `put`, `update`, and `delete` operations
- Doubly linked list plus hash map design
- TTL expiry with Unix timestamps
- Capacity management with least-recently-used eviction
- Persistence to `lru_cache.txt`
- Reloads persisted cache entries on startup
- Interactive CLI for manual testing

## Why `std::list` and `std::unordered_map`

The cache stores entries in a `std::list` because list nodes can be moved to the
front in O(1) time and removed from the back in O(1) time. The front of the list
is the most recently used entry, and the back is the least recently used entry.

The cache also stores a `std::unordered_map` from key to list iterator. This
allows direct average O(1) lookup of a cache entry without scanning the list.

Together, these two structures provide the standard LRU cache design:

- Hash map: find an entry by key quickly
- Doubly linked list: update recency and evict the oldest entry quickly

## Build

```sh
make
```

## Run

```sh
./lru_cache
```

The CLI asks for cache capacity first, then shows a menu for all cache
operations.

## Clean

```sh
make clean
```
