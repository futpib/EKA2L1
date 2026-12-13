#pragma once

#include <emscripten/emscripten.h>

// Installing firmware stubs invalidates the folded directory index after
// nearly every package. Read the current MEMFS listing in enumeration order,
// without copying the directory across the Wasm boundary. A hit replaces the
// spelling in place. Return zero for a miss and -1 for the host Unicode path.
EM_JS(int, lookup_memfs_ascii, (const char *folder, char *name, unsigned size), {
    try {
        const path = UTF8ToString(folder);
        const spelling = UTF8ToString(name);
        if (!size || size > 255 || spelling.length !== size || /[^ -~]/.test(spelling) ||
            spelling.includes('/') || path.includes('\\\\')) return -1;
        const dir = FS.lookupPath(path, {follow: true}).node;
        if (!FS.isDir(dir.mode) || dir.mount.type !== MEMFS) return -1;
        const key = spelling.toLowerCase();
        for (const entry of FS.readdir(path)) {
            if (/[^ -~]/.test(entry)) return -1;
            if (entry.length === size && entry.toLowerCase() === key) {
                for (let i = 0; i < size; i++) HEAPU8[name + i] = entry.charCodeAt(i);
                return 1;
            }
        }
        return 0;
    } catch (_) {
        return -1;
    }
});
