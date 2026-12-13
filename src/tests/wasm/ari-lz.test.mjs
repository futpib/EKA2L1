// Exercise both word layouts, including the last cumulative count, a full
// frequency tie and a match which crosses the end of the history ring.
import assert from 'node:assert/strict';
import {createOriginalSymbolStep} from '../../emu/wasm-js/ari-lz-semantics.mjs';

function fixture(offset, match, ties) {
    const region = (base, length) => {
        const bytes = new Uint8Array(new ArrayBuffer(length + offset), offset);
        return {base, bytes, view: new DataView(bytes.buffer, offset)};
    };
    const codeBase = 0x8000, object = region(0x100000, 0x6470), stack = region(0x200000, 128);
    const input = region(0x300000, 16), output = region(0x400000, 100);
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
    const step = createOriginalSymbolStep({registers: r, object, stack, input, output, codeBase});
    return {step, r, object, stack, output};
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
        const same = other => {
            assert.deepEqual(test.r, other.r);
            for (const name of ['object', 'stack', 'output']) assert.deepEqual(test[name].bytes, other[name].bytes);
        };
        assert.equal(test.step(slots - 1), 0);
        same(initial);
        assert.equal(test.step(slots), slots);
        same(expected);
    }
}
