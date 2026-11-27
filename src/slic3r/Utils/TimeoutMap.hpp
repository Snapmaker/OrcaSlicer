#ifndef slic3r_TimeoutMap_hpp_
#define slic3r_TimeoutMap_hpp_

#include <atomic>
#include <map>
#include <mutex>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <thread>
#include <functional>
#include <type_traits>
#include <vector>

namespace Slic3r {

// Check if type is a shared_ptr
template<typename T>
struct is_shared_ptr : std::false_type {};

template<typename T>
struct is_shared_ptr<std::shared_ptr<T>> : std::true_type {};

// Check if type has an on_timeout method
template<typename T, typename = void>
struct has_on_timeout : std::false_type {};

template<typename T>
struct has_on_timeout<T, std::void_t<decltype(std::declval<T>().on_timeout())>> : std::true_type {};

template<typename T, typename = void>
struct has_timeout_callback : std::false_type {};

template<typename T>
struct has_timeout_callback<T, 
    std::void_t<decltype(std::declval<T>().timeout_cb)>> : std::true_type {};

// A thread-safe map container that automatically removes entries after a timeout period
template<typename K, typename V>
class TimeoutMap {
public:
    // Clock type used for timing
    using clock_type = std::chrono::steady_clock;
    using time_point = std::chrono::time_point<clock_type>;
    
    // Special timeout value indicating item should never expire
    static constexpr std::chrono::milliseconds INFINITE_TIMEOUT{std::chrono::milliseconds::max()};

    // Container for map items with timeout information
    struct Item {
        V value;                // The stored value
        time_point expire_time; // When this item expires
        bool never_expire;      // Flag indicating if item should never expire
        bool paused = false;    // Expiry suspended by pause() until the next update_timeout()
        
        // Constructor initializes item with value and timeout duration
        Item(V v, std::chrono::milliseconds timeout) 
            : value(std::move(v))
            , expire_time(clock_type::now() + timeout)
            , never_expire(timeout == INFINITE_TIMEOUT)
        {}

        // The one expiry rule of the map: an item is due when it neither lives forever nor is
        // paused and its time has come. Every reader and the checker thread decide by it.
        bool expired(time_point now) const { return ! never_expire && ! paused && expire_time <= now; }
    };

    // Constructor starts background thread for checking timeouts
    TimeoutMap(std::chrono::milliseconds default_timeout = std::chrono::milliseconds(30000))
        : m_default_timeout(default_timeout)
        , m_running(true) {
        m_check_thread = std::thread([this]() { check_timeouts(); });
    }

    // Destructor ensures background thread is stopped and joined
    ~TimeoutMap() {
        // Unlocked: on Windows, ExitProcess may have killed the checker while it held m_mutex.
        m_running = false;
        m_wake.notify_all();
        if (m_check_thread.joinable()) {
            m_check_thread.join();
        }
    }

    // Add an item that never expires
    bool add_infinite(const K& key, V value) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_items[key] = std::make_shared<Item>(std::move(value), INFINITE_TIMEOUT);
        return true;
    }

    // Add an item with optional custom timeout
    bool add(const K& key, V value, std::chrono::milliseconds timeout = std::chrono::milliseconds(0)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (timeout.count() == 0) timeout = m_default_timeout;
        m_items[key] = std::make_shared<Item>(std::move(value), timeout);
        return true;
    }

    // Remove an item by key
    void remove(const K& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_items.erase(key);
    }

    // Get value by key, returns nullptr if expired or not found
    std::shared_ptr<V> get(const K& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_items.find(key);
        if (it != m_items.end()) {
            if (! it->second->expired(clock_type::now())) {
                return std::make_shared<V>(it->second->value);
            } else {
                m_items.erase(it);
            }
        }
        return nullptr;
    }

    // Get and remove value, useful for one-time callbacks
    std::shared_ptr<V> get_and_remove(const K& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_items.find(key);
        if (it != m_items.end()) {
            if (! it->second->expired(clock_type::now())) {
                auto value = std::make_shared<V>(it->second->value);
                m_items.erase(it);
                return value;
            } else {
                m_items.erase(it);
            }
        }
        return nullptr;
    }

    // Check if key exists and has not expired
    bool exists(const K& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_items.find(key);
        if (it != m_items.end()) {
            if (! it->second->expired(clock_type::now())) {
                return true;
            } else {
                m_items.erase(it);
            }
        }
        return false;
    }

    // Update timeout for an existing item. Also ends a pause(): the item is armed afresh.
    bool update_timeout(const K& key, std::chrono::milliseconds timeout) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_items.find(key);
        if (it != m_items.end()) {
            it->second->expire_time = clock_type::now() + timeout;
            it->second->paused      = false;
            return true;
        }
        return false;
    }

    // Suspend the expiry of an item while its owner is busy with something whose duration is not
    // known in advance (a modal dialog, a transfer); update_timeout() arms it again. False when
    // the key is not in the map.
    bool pause(const K& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_items.find(key);
        if (it == m_items.end())
            return false;
        it->second->paused = true;
        return true;
    }

    // Clear all items from the map
    void clear() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_items.clear();
    }

    // Get current number of items
    size_t size() {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_items.size();
    }

    // No iterators: a range-for would walk m_items unlocked while the checker thread erases expiring
    // entries; callers use get_snapshot().

    // Get a snapshot of current state
    std::vector<std::pair<K, V>> get_snapshot() {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<std::pair<K, V>> snapshot;
        snapshot.reserve(m_items.size());
        for (const auto& [key, item] : m_items) {
            snapshot.emplace_back(key, item->value);
        }
        return snapshot;
    }

private:
    // Background thread function to check for expired items
    void check_timeouts() {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (m_running) {
            if (m_wake.wait_for(lock, std::chrono::seconds(1), [this] { return ! m_running; }))
                break;

            auto now = clock_type::now();
            
            for (auto it = m_items.begin(); it != m_items.end();) {
                if (it->second->expired(now)) {
                    // Handle timeout callbacks for different types
                    if constexpr (has_timeout_callback<V>::value) {
                        if (it->second->value.timeout_cb) {
                            it->second->value.timeout_cb();
                        }
                    }
                    else if constexpr (has_on_timeout<V>::value) {
                        it->second->value.on_timeout();
                    }
                    else if constexpr (is_shared_ptr<V>::value && 
                                     has_on_timeout<typename V::element_type>::value) {
                        if (it->second->value) {
                            it->second->value->on_timeout();
                        }
                    }
                    
                    it = m_items.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    // Member variables
    std::map<K, std::shared_ptr<Item>> m_items;        // Storage for timed items
    mutable std::mutex m_mutex;                        // Mutex for thread safety
    std::chrono::milliseconds m_default_timeout;       // Default timeout duration
    std::thread m_check_thread;                        // Background check thread
    std::condition_variable m_wake;                    // Ends the check thread's wait on destruction
    std::atomic<bool> m_running;                       // Thread control flag
};

}
#endif