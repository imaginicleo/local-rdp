#pragma once
#include <algorithm>
#include <any>
#include <cstdint>
#include <functional>
#include <mutex>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace lrdp::utils {

/// Lightweight thread-safe control-plane EventBus (for low-frequency state/telemetry broadcasts).
/// NOTE: Never route high-frequency video/audio/mouse hot paths through EventBus!
class EventBus {
public:
    using SubscriptionId = uint64_t;

    template <typename EventT>
    SubscriptionId subscribe(std::function<void(const EventT&)> handler) {
        std::lock_guard<std::mutex> lk(mu_);
        SubscriptionId id = ++nextId_;
        auto& list = handlers_[std::type_index(typeid(EventT))];
        list.push_back(Entry{
            id,
            [fn = std::move(handler)](const std::any& payload) {
                fn(std::any_cast<const EventT&>(payload));
            }
        });
        return id;
    }

    void unsubscribe(SubscriptionId id) {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [_, list] : handlers_) {
            list.erase(
                std::remove_if(list.begin(), list.end(), [id](const Entry& e) { return e.id == id; }),
                list.end()
            );
        }
    }

    template <typename EventT>
    void publish(const EventT& ev) const {
        std::vector<std::function<void(const std::any&)>> snapshot;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = handlers_.find(std::type_index(typeid(EventT)));
            if (it == handlers_.end()) return;
            snapshot.reserve(it->second.size());
            for (const auto& entry : it->second) {
                snapshot.push_back(entry.fn);
            }
        }
        std::any boxed(ev);
        for (const auto& fn : snapshot) {
            fn(boxed);
        }
    }

private:
    struct Entry {
        SubscriptionId id;
        std::function<void(const std::any&)> fn;
    };

    mutable std::mutex mu_;
    SubscriptionId nextId_ = 0;
    std::unordered_map<std::type_index, std::vector<Entry>> handlers_;
};

} // namespace lrdp::utils
