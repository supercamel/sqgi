#pragma once
#include <unordered_map>

namespace oo_lru_ns {
struct Node {
    Int key, val;
    Node *prev, *next;
    Node(Int k, Int v) : key(k), val(v), prev(nullptr), next(nullptr) {}
};

struct Cache {
    Int cap, count;
    Node *head, *tail;
    std::unordered_map<Int, Node *> map;
    explicit Cache(Int c) : cap(c), count(0), head(nullptr), tail(nullptr) {}
    ~Cache() {
        Node *cur = head;
        while (cur) {
            Node *nxt = cur->next;
            delete cur;
            cur = nxt;
        }
    }
    void unlink(Node *node) {
        if (node->prev) node->prev->next = node->next;
        else head = node->next;
        if (node->next) node->next->prev = node->prev;
        else tail = node->prev;
        node->prev = nullptr;
        node->next = nullptr;
    }
    void push_front(Node *node) {
        node->prev = nullptr;
        node->next = head;
        if (head) head->prev = node;
        else tail = node;
        head = node;
    }
    Int get(Int k) {
        auto it = map.find(k);
        if (it == map.end()) return -1;
        Node *node = it->second;
        if (node != head) {
            unlink(node);
            push_front(node);
        }
        return node->val;
    }
    void put(Int k, Int v) {
        auto it = map.find(k);
        if (it != map.end()) {
            Node *node = it->second;
            node->val = v;
            if (node != head) {
                unlink(node);
                push_front(node);
            }
            return;
        }
        if (count == cap) {
            Node *victim = tail;
            unlink(victim);
            map.erase(victim->key);
            delete victim;
            --count;
        }
        Node *node = new Node(k, v);
        push_front(node);
        map[k] = node;
        ++count;
    }
};
} // namespace oo_lru_ns

BENCH_NOINLINE Int oo_lru_cache(Int n) {
    oo_lru_ns::Cache cache(8);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int k = (i * 5 + (i >> 3)) & 15;
        Int v = cache.get(k);
        if (v < 0) {
            Int nv = (i * 13 + 7) & 1023;
            cache.put(k, nv);
            total = (total + nv) & 0x3fffffff;
        } else {
            total = (total + v * 3) & 0x3fffffff;
        }
    }
    return total;
}
