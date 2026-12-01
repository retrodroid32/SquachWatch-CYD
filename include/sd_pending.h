// Allocation-free queue: destination and schema travel with each row.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
namespace SdPending {
enum Kind : uint8_t { DAILY, EVIDENCE, ADVERT };
struct Batch {
    char path[40] = {};
    Kind kind = DAILY;
    uint16_t len = 0, rows = 0;
    char data[512];
};
class Queue {
    struct Header { char path[40]; uint16_t len; Kind kind; };
    uint8_t _data[512] = {};
    uint16_t _used = 0, _rows = 0;
public:
    size_t used() const { return _used; }
    uint16_t rows() const { return _rows; }
    bool push(const char* path, Kind kind, const char* data, size_t n) {
        if (!path || !data || !n || strlen(path) >= 40 ||
            n > sizeof(_data) - sizeof(Header) ||
            sizeof(Header) + n > sizeof(_data) - _used) return false;
        Header h = {};
        strcpy(h.path, path); h.len = (uint16_t)n; h.kind = kind;
        memcpy(_data + _used, &h, sizeof h);
        memcpy(_data + _used + sizeof h, data, n);
        _used += sizeof h + n; ++_rows; return true;
    }
    bool take(Batch& b) {
        b.len = b.rows = 0;
        size_t consumed = 0;
        while (consumed < _used) {
            Header h; memcpy(&h, _data + consumed, sizeof h);
            if (b.rows && (strcmp(b.path, h.path) || b.kind != h.kind)) break;
            if (!b.rows) { strcpy(b.path, h.path); b.kind = h.kind; }
            memcpy(b.data + b.len, _data + consumed + sizeof h, h.len);
            b.len += h.len; ++b.rows; consumed += sizeof h + h.len;
        }
        if (!b.rows) return false;
        memmove(_data, _data + consumed, _used - consumed);
        _used -= consumed; _rows -= b.rows; return true;
    }
    // Deleting a file must not resurrect its pre-delete buffered records.
    // Keep FIFO ordering and every record destined for a different file.
    uint16_t erase(const char* path) {
        if (!path) return 0;
        size_t in = 0, out = 0;
        uint16_t removed = 0;
        while (in < _used) {
            Header h; memcpy(&h, _data + in, sizeof h);
            const size_t bytes = sizeof h + h.len;
            if (!strcmp(path, h.path)) ++removed;
            else {
                if (in != out) memmove(_data + out, _data + in, bytes);
                out += bytes;
            }
            in += bytes;
        }
        _used = out; _rows -= removed;
        return removed;
    }
    uint16_t clear() { uint16_t n = _rows; _rows = _used = 0; return n; }
};
}
