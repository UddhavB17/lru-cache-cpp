#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <list>
#include <sstream>
#include <string>
#include <unordered_map>

using Clock = std::chrono::system_clock;
using Seconds = std::chrono::seconds;

class LRUCache {
private:
    struct CacheEntry {
        std::string key;
        std::string value;
        std::int64_t expiresAt;
    };

    std::size_t capacity_;
    std::string persistenceFile_;

    // A std::list is used because moving an entry to the front and removing the
    // least recently used entry from the back are both O(1), and iterators stay
    // valid when other entries are moved.
    std::list<CacheEntry> entries_;

    // An unordered_map is used because it gives average O(1) key lookup. Each
    // map value points directly into entries_, so get/put/delete do not need to
    // scan the linked list.
    std::unordered_map<std::string, std::list<CacheEntry>::iterator> index_;

    // Returns the current Unix timestamp in seconds so TTL values can be stored
    // in memory and persisted in a simple text format.
    static std::int64_t now() {
        return std::chrono::duration_cast<Seconds>(Clock::now().time_since_epoch()).count();
    }

    // Splits one persisted line into key, value, and expiry fields. Tab
    // separators keep values with spaces readable while still making parsing
    // straightforward with only the standard library.
    static bool parsePersistedLine(const std::string& line,
                                   std::string& key,
                                   std::string& value,
                                   std::int64_t& expiresAt) {
        std::size_t firstTab = line.find('\t');
        std::size_t secondTab = line.find('\t', firstTab == std::string::npos ? 0 : firstTab + 1);

        if (firstTab == std::string::npos || secondTab == std::string::npos) {
            return false;
        }

        key = line.substr(0, firstTab);
        value = line.substr(firstTab + 1, secondTab - firstTab - 1);

        std::istringstream expiryStream(line.substr(secondTab + 1));
        return static_cast<bool>(expiryStream >> expiresAt);
    }

    // Checks one list iterator for TTL expiry. Keeping this in a helper makes
    // all operations apply the same expiration rule.
    bool isExpired(std::list<CacheEntry>::iterator entry) const {
        return entry->expiresAt <= now();
    }

    // Removes a known entry from both the list and the hash table. This keeps
    // the two data structures synchronized after deletes, expiry, and eviction.
    void eraseEntry(std::list<CacheEntry>::iterator entry) {
        index_.erase(entry->key);
        entries_.erase(entry);
    }

    // Moves a known entry to the front of the linked list. The front represents
    // the most recently used item, while the back represents the LRU eviction
    // candidate.
    void markAsRecentlyUsed(std::list<CacheEntry>::iterator entry) {
        entries_.splice(entries_.begin(), entries_, entry);
    }

    // Removes all expired entries before capacity decisions and display
    // operations. The loop is careful to advance before erasing invalidated
    // iterators.
    void removeExpiredEntries() {
        for (auto entry = entries_.begin(); entry != entries_.end();) {
            if (entry->expiresAt <= now()) {
                auto expired = entry++;
                eraseEntry(expired);
            } else {
                ++entry;
            }
        }
    }

    // Enforces the fixed cache capacity by repeatedly evicting from the back of
    // the list, where the least recently used entry always lives.
    void evictLeastRecentlyUsed() {
        while (entries_.size() > capacity_) {
            auto lru = std::prev(entries_.end());
            eraseEntry(lru);
        }
    }

public:
    // Creates a cache with a fixed capacity and persistence file. Loading during
    // construction gives the CLI startup behavior requested by the prompt.
    LRUCache(std::size_t capacity, std::string persistenceFile)
        : capacity_(capacity), persistenceFile_(std::move(persistenceFile)) {
        loadFromFile();
    }

    // Looks up a key in average O(1) time using the hash table. A successful get
    // refreshes LRU order by moving the entry to the front of the linked list.
    bool get(const std::string& key, std::string& value) {
        auto found = index_.find(key);
        if (found == index_.end()) {
            return false;
        }

        if (isExpired(found->second)) {
            eraseEntry(found->second);
            persistToFile();
            return false;
        }

        markAsRecentlyUsed(found->second);
        value = entries_.front().value;
        persistToFile();
        return true;
    }

    // Inserts a new key or replaces an existing key in average O(1) time. TTL is
    // stored as an absolute expiry timestamp so persistence reloads remain valid.
    void put(const std::string& key, const std::string& value, std::int64_t ttlSeconds) {
        removeExpiredEntries();

        std::int64_t expiresAt = now() + ttlSeconds;
        auto found = index_.find(key);
        if (found != index_.end()) {
            found->second->value = value;
            found->second->expiresAt = expiresAt;
            markAsRecentlyUsed(found->second);
        } else {
            entries_.push_front({key, value, expiresAt});
            index_[key] = entries_.begin();
        }

        evictLeastRecentlyUsed();
        persistToFile();
    }

    // Updates an existing, non-expired key without creating a new entry. This is
    // separate from put so callers can distinguish "replace only" semantics.
    bool update(const std::string& key, const std::string& value, std::int64_t ttlSeconds) {
        auto found = index_.find(key);
        if (found == index_.end()) {
            return false;
        }

        if (isExpired(found->second)) {
            eraseEntry(found->second);
            persistToFile();
            return false;
        }

        found->second->value = value;
        found->second->expiresAt = now() + ttlSeconds;
        markAsRecentlyUsed(found->second);
        persistToFile();
        return true;
    }

    // Deletes a key in average O(1) time by using the hash table to find the
    // linked-list node directly.
    bool remove(const std::string& key) {
        auto found = index_.find(key);
        if (found == index_.end()) {
            return false;
        }

        eraseEntry(found->second);
        persistToFile();
        return true;
    }

    // Prints live entries from most recently used to least recently used. It
    // also cleans up expired entries so displayed state matches usable state.
    void display() {
        removeExpiredEntries();
        persistToFile();

        if (entries_.empty()) {
            std::cout << "Cache is empty.\n";
            return;
        }

        std::cout << "Most recent -> least recent:\n";
        for (const CacheEntry& entry : entries_) {
            std::cout << "Key: " << entry.key
                      << " | Value: " << entry.value
                      << " | TTL remaining: " << (entry.expiresAt - now()) << "s\n";
        }
    }

    // Writes non-expired cache entries to a .txt file. The persisted order is
    // the linked-list order, so reload keeps the same LRU priority.
    void persistToFile() {
        std::ofstream output(persistenceFile_);
        if (!output) {
            std::cerr << "Warning: could not write cache file: " << persistenceFile_ << '\n';
            return;
        }

        for (const CacheEntry& entry : entries_) {
            if (entry.expiresAt > now()) {
                output << entry.key << '\t' << entry.value << '\t' << entry.expiresAt << '\n';
            }
        }
    }

    // Loads non-expired entries from the .txt persistence file during startup.
    // Invalid or expired lines are ignored so a damaged file does not break the
    // interactive CLI.
    void loadFromFile() {
        std::ifstream input(persistenceFile_);
        if (!input) {
            return;
        }

        entries_.clear();
        index_.clear();

        std::string line;
        while (std::getline(input, line)) {
            std::string key;
            std::string value;
            std::int64_t expiresAt = 0;

            if (!parsePersistedLine(line, key, value, expiresAt) || key.empty() || expiresAt <= now()) {
                continue;
            }

            entries_.push_back({key, value, expiresAt});
            auto inserted = std::prev(entries_.end());
            index_[key] = inserted;

            if (entries_.size() > capacity_) {
                eraseEntry(std::prev(entries_.end()));
            }
        }

        persistToFile();
    }

    // Returns the number of currently usable entries. Expired entries are first
    // removed so the count never includes stale data.
    std::size_t size() {
        removeExpiredEntries();
        persistToFile();
        return entries_.size();
    }
};

// Prints every CLI command so the cache can be manually tested without reading
// the source code.
void printMenu() {
    std::cout << "\n===== C++17 LRU Cache =====\n";
    std::cout << "1. Get key\n";
    std::cout << "2. Put key\n";
    std::cout << "3. Update key\n";
    std::cout << "4. Delete key\n";
    std::cout << "5. Display cache\n";
    std::cout << "6. Show size\n";
    std::cout << "7. Exit\n";
    std::cout << "Choose an option: ";
}

// Reads an integer menu choice and recovers from invalid input so the CLI loop
// does not get stuck after a typo.
int readChoice() {
    int choice = 0;
    if (!(std::cin >> choice)) {
        std::cin.clear();
        std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
        return -1;
    }

    std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    return choice;
}

// Reads one complete line for keys and values so values can include spaces.
std::string readLine(const std::string& prompt) {
    std::cout << prompt;
    std::string text;
    std::getline(std::cin, text);
    return text;
}

// Reads a positive TTL value in seconds. A positive TTL is required because a
// zero or negative TTL would create an immediately expired entry.
std::int64_t readTtlSeconds() {
    while (true) {
        std::cout << "TTL in seconds: ";
        std::int64_t ttl = 0;
        if (std::cin >> ttl && ttl > 0) {
            std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            return ttl;
        }

        std::cin.clear();
        std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
        std::cout << "Enter a positive whole number.\n";
    }
}

// Handles the get operation and prints whether the key was found or expired.
void handleGet(LRUCache& cache) {
    std::string key = readLine("Key: ");
    std::string value;
    if (cache.get(key, value)) {
        std::cout << "Found value: " << value << '\n';
    } else {
        std::cout << "Key not found or expired.\n";
    }
}

// Handles the put operation, which creates or replaces a key and may evict the
// least recently used entry if capacity is exceeded.
void handlePut(LRUCache& cache) {
    std::string key = readLine("Key: ");
    std::string value = readLine("Value: ");
    std::int64_t ttl = readTtlSeconds();

    cache.put(key, value, ttl);
    std::cout << "Entry stored.\n";
}

// Handles update separately from put so manual testing can confirm missing keys
// are not accidentally inserted.
void handleUpdate(LRUCache& cache) {
    std::string key = readLine("Key: ");
    std::string value = readLine("New value: ");
    std::int64_t ttl = readTtlSeconds();

    if (cache.update(key, value, ttl)) {
        std::cout << "Entry updated.\n";
    } else {
        std::cout << "Key not found or expired; nothing updated.\n";
    }
}

// Handles deletion and reports whether an entry was actually removed.
void handleDelete(LRUCache& cache) {
    std::string key = readLine("Key: ");
    if (cache.remove(key)) {
        std::cout << "Entry deleted.\n";
    } else {
        std::cout << "Key not found.\n";
    }
}

// Reads initial cache capacity from the user before constructing the cache, so
// the same executable can test different eviction sizes.
std::size_t readCapacity() {
    while (true) {
        std::cout << "Cache capacity: ";
        std::size_t capacity = 0;
        if (std::cin >> capacity && capacity > 0) {
            std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            return capacity;
        }

        std::cin.clear();
        std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
        std::cout << "Enter a positive whole number.\n";
    }
}

// Runs the interactive CLI, loads persisted state on startup, and persists each
// mutation so data survives process restarts.
int main() {
    const std::string persistenceFile = "lru_cache.txt";
    std::size_t capacity = readCapacity();
    LRUCache cache(capacity, persistenceFile);

    std::cout << "Loaded cache from " << persistenceFile << ".\n";

    while (true) {
        printMenu();
        int choice = readChoice();

        switch (choice) {
            case 1:
                handleGet(cache);
                break;
            case 2:
                handlePut(cache);
                break;
            case 3:
                handleUpdate(cache);
                break;
            case 4:
                handleDelete(cache);
                break;
            case 5:
                cache.display();
                break;
            case 6:
                std::cout << "Live entries: " << cache.size() << '\n';
                break;
            case 7:
                cache.persistToFile();
                std::cout << "Cache saved. Goodbye.\n";
                return 0;
            default:
                std::cout << "Invalid option. Choose 1 through 7.\n";
                break;
        }
    }
}
