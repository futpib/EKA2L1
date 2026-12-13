// Exercise both word layouts, including the last cumulative count, a full
// frequency tie and a match which crosses the end of the history ring.
import assert from 'node:assert/strict';
import {createOriginalSymbolStep, createOriginalSymbolFactory} from '../../emu/wasm-js/ari-lz-semantics.mjs';
import {prepareArithmeticIndex} from '../../emu/wasm-js/ari-lz-prepare.mjs';

function fixture(offset, match, ties, continuous = false, capacity = 100) {
    const region = (base, length) => {
        const bytes = new Uint8Array(new ArrayBuffer(length + offset), offset);
        return {base, bytes, view: new DataView(bytes.buffer, offset)};
    };
    const codeBase = 0x8000, object = region(0x100000, 0x6470), stack = region(0x200000, 128);
    const input = region(0x300000, capacity > 100 ? 4096 : 16), output = region(0x400000, capacity);
    const r = new Uint32Array(17), set = (pos, value) => object.view.setUint32(pos, value, true);
    r[6] = 4094; r[7] = object.base; r[11] = stack.base + 124; r[13] = stack.base + 64;
    r[15] = codeBase + 0x9768;
    for (const [pos, table] of [[0x48, 0x5434], [0x4c, 0x84], [0x50, 0x570],
        [0x54, 0xa5c], [0x58, 0x4a60], [0x5c, 0x4f48]]) set(pos, object.base + table);
    set(0x64, input.base); set(0x68, output.base); set(0x74, output.bytes.length); set(0x7c, 0x20000);
    for (let i = 0; i < 314; i++) {
        set(0x84 + 4 * (i + 1), !ties && i < 313 ? 2 : 1);
        set(0x570 + 4 * i, ties ? 314 - i : 627 - 2 * i);
    }
    // An all-zero bit stream selects the last symbol, then position 4095.
    set(0x4f48 + 314 * 4, match ? 313 : 99);
    for (let i = 0; i < 4096; i++) {
        set(0xa5c + 4 * i, 4096 - i);
        object.bytes[0x5434 + i] = i & 255;
    }
    const step = createOriginalSymbolStep({registers: r, object, stack, input, output, codeBase, continuous});
    return {step, r, object, stack, input, output, codeBase};
}

function same(test, expected) {
    assert.deepEqual(test.r, expected.r);
    for (const name of ['object', 'stack', 'output']) assert.deepEqual(test[name].bytes, expected[name].bytes);
}

for (const match of [false, true]) for (const ties of [false, true]) {
    const expected = fixture(1, match, ties);
    const slots = expected.step(10000);
    assert(slots > 0);
    assert.equal(expected.r[2], match ? 60 : 1);
    assert.equal(expected.r[6], match ? 58 : 4095);
    if (match) assert.deepEqual(expected.output.bytes.slice(0, 60), Uint8Array.from({length: 60}, (_, i) => i - 2));
    else assert.equal(expected.stack.bytes[79], 99);
    assert.equal(expected.object.view.getUint32(0x570 + 313 * 4, true), ties ? 1 : 2);
    for (const offset of [0, 1, 2, 3]) {
        const test = fixture(offset, match, ties);
        const initial = fixture(offset, match, ties);
        assert.equal(test.step(slots - 1), 0);
        same(test, initial);
        assert.equal(test.step(slots), slots);
        same(test, expected);
    }
}

function singleSteps(state, budget) {
    let charged = 0;
    while (charged < budget) {
        const n = state.step(budget - charged);
        if (!n) break;
        charged += n;
    }
    return charged;
}

// Exercise partial groups, rank swaps, carry of an unmatched byte, a
// failed preview after successful symbols, and the rescale boundary.
for (const match of [false, true]) for (const ties of [false, true]) {
    const first = fixture(0, match, ties).step(10000);
    for (const budget of [first - 1, first, first + 1, 4840, 100000]) {
        for (const offset of [0, 1]) {
            const test = fixture(offset, match, ties, true), expected = fixture(1, match, ties);
            for (const limit of [budget, 4840, 100000, 100000]) {
                const slots = singleSteps(expected, limit);
                assert.equal(test.step(limit), slots);
                assert(slots <= limit);
                same(test, expected);
            }
        }
    }
}
{
    const test = fixture(0, false, false, true), expected = fixture(0, false, false);
    for (const state of [test, expected]) state.object.view.setUint32(0x570, 0x7ffd, true);
    assert.equal(test.step(100000), singleSteps(expected, 100000));
    same(test, expected);
    assert.equal(test.object.view.getUint32(0x570, true), 0x7fff);
    assert.equal(test.step(100000), 0);
}

// The guest input has a distinct virtual address but maps just before
// (or directly into) another allocation. Only the disjoint prefix is safe.
for (const stop of ['object', 'stack', 'output']) for (const prefix of [0, 1, 3, 12]) {
    const state = fixture(0, false, true), {r, codeBase} = state;
    const memory = new Uint8Array(0x20000), cpu = 0x1000;
    const words = new Uint32Array(memory.buffer, cpu, 32);
    words.set(r);
    const host = {object: 0x2000, stack: 0x12000, output: 0x10000};
    for (const name of Object.keys(host)) memory.set(state[name].bytes, host[name]);
    const resolve = (owner, address, size, write) => {
        assert.equal(owner, cpu);
        if (!write && address === state.input.base) return host[stop] - prefix;
        for (const name of Object.keys(host)) {
            if (address === state[name].base && size === state[name].bytes.length) return host[name];
        }
        return 0;
    };
    const configure = createOriginalSymbolFactory([{codeBase}]);
    const [entry] = configure({geometry: [128, 0, 64, 68, 72, 76, 80, 84], heap: () => memory,
        continuous: true, window: () => 100000, resolve}).entries;
    state.input.bytes = state.input.bytes.subarray(0, prefix);
    const original = memory.slice(), expected = singleSteps(state, 100000);
    assert.equal(entry.execute(cpu, 4840, 1, 1, 1, 0), expected);
    if (prefix === 0) assert.deepEqual(memory, original);
    if (prefix >= 3) assert(expected > 0);
    assert.deepEqual(words.subarray(0, 17), r);
    for (const name of Object.keys(host)) {
        assert.deepEqual(memory.subarray(host[name], host[name] + state[name].bytes.length), state[name].bytes);
    }
}

// Both a second load and an index prepared before the first load must
// honor new allocations, a different history and a different budget.
for (const kind of ['literal', 'match', 'prepared']) {
    const match = kind === 'match', prepared = kind === 'prepared';
    const memory = new Uint8Array(0x24000), cpu = 0x1000, words = new Uint32Array(memory.buffer, cpu, 32);
    const host = {object: 0x2000, stack: 0x9000, output: 0x10000, input: 0x20000};
    let expected, generation = 0;
    const resolve = (owner, address, size) => {
        assert.equal(owner, cpu);
        for (const name of Object.keys(host)) {
            const delta = address - expected[name].base;
            if (delta >= 0 && delta + size <= expected[name].bytes.length) return host[name] + delta;
        }
        return 0;
    };
    function fresh() {
        const state = fixture(0, match, true, false, 65536);
        if (match) for (let i = 1; i <= 314; i++) state.object.view.setUint32(0x4f48 + i * 4, 313, true);
        if (prepared) {
            const {object, input} = state;
            input.view.setUint32(0, 65536, true);
            for (let i = 7; i < input.bytes.length; i++) input.bytes[i] = i * 37;
            object.view.setUint32(0x64, input.base + 7, true);
            object.view.setUint32(0x6c, 128, true);
            for (let i = 1; i <= 314; i++) {
                object.view.setUint32(0x4a60 + (i - 1) * 4, i, true);
                object.view.setUint32(0x4f48 + i * 4, i - 1, true);
            }
            for (let i = 4096, sum = 0; i > 0; i--) {
                sum += Math.floor(10000 / (i + 200));
                object.view.setUint32(0xa5c + (i - 1) * 4, sum, true);
            }
        }
        return state;
    }
    const sample = fresh();
    const archive = prepared && prepareArithmeticIndex([sample.input.bytes]);
    const configure = encoded => createOriginalSymbolFactory([{codeBase: 0x8000}], encoded)({
        geometry: [128, 0, 64, 68, 72, 76, 80, 84], heap: () => memory,
        continuous: true, diagnostics: true, window: () => 0, resolve});
    if (prepared) {
        assert(archive.symbols > 96 && archive.groups > 1);
        if (Uint8Array.fromBase64 && Uint8Array.prototype.toBase64)
            assert.throws(() => configure(archive.encoded.slice(0, -4)), /arithmetic index/i);
    }
    const {entries: [entry], stats} = configure(archive?.encoded);
    let groupCost = 0;
    for (let i = 0; i < 96; i++) groupCost += sample.step(100000);
    function load(change, budgets = [groupCost, 450000, 25000]) {
        expected = fresh();
        const {r} = expected;
        change?.(expected);
        words.fill(0);
        words.set(r);
        for (const name of Object.keys(host)) memory.set(expected[name].bytes, host[name]);
        generation++;
        const before = stats.reused;
        for (const limit of budgets) {
            const count = singleSteps(expected, limit);
            assert.equal(entry.execute(cpu, limit, generation, 1, 1, 0), count);
            assert.deepEqual(words.subarray(0, 17), r);
            for (const name of Object.keys(host)) {
                assert.deepEqual(memory.subarray(host[name], host[name] + expected[name].bytes.length), expected[name].bytes);
            }
        }
        return stats.reused - before;
    }
    const supported = !!Uint8Array.prototype.toBase64;
    const indexed = prepared && supported && !!Uint8Array.fromBase64;
    assert.equal(load() > 0, indexed);
    assert.equal(stats.recorded > 0, supported && !indexed);
    assert.equal(load(({object, r, stack, output}) => {
        r[6] = 17; r[4] = 45; r[5] = 91;
        object.bytes.fill(27, 0x5434, 0x6434);
        object.bytes[0x4f48] = 243;
        stack.bytes[79] = 123;
        output.bytes.fill(148);
    }) > 0, supported);
    assert.equal(load(({object, input, r}) => {
        r[7] = object.base += 65536;
        for (let pos = 0x48; pos <= 0x5c; pos += 4) {
            object.view.setUint32(pos, object.view.getUint32(pos, true) + 65536, true);
        }
        input.base += 8192;
        object.view.setUint32(0x64, input.base + (prepared ? 7 : 0), true);
    }, [groupCost, 8000, 150000]) > 0, supported);
    assert.equal(load(undefined, [groupCost - 1]), 0);
    for (const offset of [0x70, 0x80, 0x88, 0x574, 0xa60, 0x4a60, 0x4f4c]) {
        assert.equal(load(({object}) => { object.bytes[offset] ^= 1; }, [groupCost]), 0);
    }
    assert.equal(load(({input}) => { input.bytes[prepared ? 7 : 0] = 12; }, [groupCost]), 0);
    load(undefined, [1000, 4840, 500000, 4840]);
}

// A long member must resume indexing with a fresh model after the guest
// rescale. Its unrecorded boundary must split the chain of snapshots.
{
    const bytes = new Uint8Array(65536);
    new DataView(bytes.buffer).setUint32(0, 1 << 20, true);
    for (let i = 4; i < bytes.length; i++) bytes[i] = i * 37;
    const {encoded, symbols} = prepareArithmeticIndex([bytes]);
    assert(symbols > 0x7fff);
    const raw = Buffer.from(encoded, 'base64');
    let cursor = 0x4004, runs = 0, count = 0;
    while (cursor < raw.length) {
        const start = raw.readUInt32LE(cursor + 4), first = raw.readUInt32LE(cursor + 76);
        if (first) {
            assert(runs ? start > count : start === 0);
            runs++;
        } else assert.equal(start, count);
        count = raw.readUInt32LE(cursor + 32);
        cursor += 80 + 4 * raw.readUInt32LE(cursor + 36) + ((raw.readUInt32LE(cursor + 28) + 3) & ~3) + 5032 * first;
    }
    assert.equal(cursor, raw.length);
    assert(runs > 1);
    createOriginalSymbolFactory([], encoded)({geometry: [128, 0, 64, 68, 72, 76, 80, 84],
        heap: () => {}, resolve: () => {}, continuous: true});
}
