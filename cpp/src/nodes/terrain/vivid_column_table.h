#ifndef VIVID_COLUMN_TABLE_H
#define VIVID_COLUMN_TABLE_H

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace godot {

// column key -> its entries. Copies share everything and a write clones only the tile it falls into
// (COW-TILES): workers hold snapshots of a chunk's edits nearly all the time while a hill comes down, and
// cloning the whole table for one laid column cost the main thread up to 10 ms per blow.
template <class T>
class ColumnTable {
    using Map = std::unordered_map<int64_t, std::vector<T>>;
    static constexpr int TILES = 64; // of 4 x 4 columns, repeating every 32
    std::array<std::shared_ptr<Map>, TILES> tiles;
    static int tile_of(int64_t p_key) {
        return (int)((p_key >> 34) & 7) | (int)(((uint32_t)p_key >> 2) & 7) << 3;
    }

public:
    class const_iterator {
        friend class ColumnTable;
        const ColumnTable *table;
        int tile;
        typename Map::const_iterator at;
        void settle() { // on the next column there is, or the end
            while (tile < TILES && (!table->tiles[(size_t)tile] || at == table->tiles[(size_t)tile]->end()))
                if (++tile < TILES && table->tiles[(size_t)tile]) at = table->tiles[(size_t)tile]->begin();
        }
        const_iterator(const ColumnTable *p_table, int p_tile) : table(p_table), tile(p_tile) {}

    public:
        const typename Map::value_type &operator*() const { return *at; }
        const typename Map::value_type *operator->() const { return &*at; }
        const_iterator &operator++() { ++at; settle(); return *this; }
        bool operator==(const const_iterator &o) const { return tile == o.tile && (tile == TILES || at == o.at); }
        bool operator!=(const const_iterator &o) const { return !(*this == o); }
    };

    const_iterator begin() const {
        const_iterator i(this, 0);
        if (tiles[0]) i.at = tiles[0]->begin();
        i.settle();
        return i;
    }
    const_iterator end() const { return const_iterator(this, TILES); }
    const_iterator find(int64_t p_key) const {
        const int tile = tile_of(p_key);
        if (!tiles[(size_t)tile]) return end();
        const_iterator i(this, tile);
        i.at = tiles[(size_t)tile]->find(p_key);
        return i.at == tiles[(size_t)tile]->end() ? end() : i;
    }
    bool empty() const { return begin() == end(); }
    std::vector<T> &for_write(int64_t p_key) {
        std::shared_ptr<Map> &tile = tiles[(size_t)tile_of(p_key)];
        if (!tile) tile = std::make_shared<Map>();
        else if (tile.use_count() > 1) tile = std::make_shared<Map>(*tile);
        else std::atomic_thread_fence(std::memory_order_acquire); // the last reader is done with it
        return (*tile)[p_key];
    }
    void erase(int64_t p_key) {
        if (find(p_key) == end()) return;
        for_write(p_key); // the tile is ours from here
        tiles[(size_t)tile_of(p_key)]->erase(p_key);
    }
};

} // namespace godot

#endif // VIVID_COLUMN_TABLE_H
