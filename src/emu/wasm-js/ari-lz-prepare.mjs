// Offline only. The caller authenticates the archive and supplies its
// mode-0 members, each starting with the little-endian uncompressed size.
import assert from 'node:assert/strict';
import {Buffer} from 'node:buffer';
import {recordOriginalSymbolGroups} from './ari-lz-semantics.mjs';

function initialState(bytes, total) {
    // Match the original initialization on private, non-overlapping spans.
    // The first seventeen bits establish the arithmetic interval value.
    const registers = new Uint32Array(17);
    const object = {base: 0, view: new DataView(new ArrayBuffer(0x6470))};
    const model = new Uint32Array(object.view.buffer);
    const input = {base: 0x200000, bytes};
    const output = {base: 0x400000, bytes: new Uint8Array(total)};
    const stack = {base: 0x600000, view: new DataView(new ArrayBuffer(128))};
    registers[6] = 4096 - 60;
    registers[11] = stack.base + 124;
    registers[13] = stack.base + 64;
    registers[15] = 0x9768;
    model.set([0x5434, 0x84, 0x570, 0xa5c, 0x4a60, 0x4f48, 0, input.base + 7, output.base,
        128, bytes[6], total, 0, 0x20000, bytes[4] * 512 + bytes[5] * 2 + (bytes[6] >>> 7)], 0x48 / 4);
    for (let i = 1; i <= 314; i++) {
        model[0x84 / 4 + i] = 1;
        model[0x570 / 4 + i - 1] = 315 - i;
        model[0x4a60 / 4 + i - 1] = i;
        model[0x4f48 / 4 + i] = i - 1;
    }
    for (let i = 4096, sum = 0; i > 0; --i) {
        sum += Math.floor(10000 / (i + 200));
        model[0xa5c / 4 + i - 1] = sum;
    }
    new Uint8Array(object.view.buffer, 0x5434, registers[6]).fill(32);
    return {registers, object, input, output, stack, codeBase: 0};
}

export function prepareArithmeticIndex(members) {
    assert.equal(new Uint8Array(new Uint16Array([1]).buffer)[0], 1, 'Little-endian packager required');
    const chunks = [];
    let groups = 0, symbols = 0;
    function record(stream, group) {
        const {count, low, high, value, mask, byte, data, written, codes, after, first, before} = group;
        if (!groups) chunks.push(stream.positions);
        // restoreArithmeticIndex reads twenty header words, the decisions,
        // the exact consumed input (word padded), then an initial model
        // only at the beginning of a member or immediately after rescaling.
        const header = Uint32Array.of(stream.total, count, low, high, value, mask, byte, data.length,
            written, codes.length, after.cost, after.low, after.high, after.value, after.mask, after.byte,
            after.model, after.r1, after.ip, +first);
        chunks.push(Buffer.from(header.buffer), Buffer.from(codes.buffer), data, Buffer.alloc(-data.length & 3));
        if (first) chunks.push(before.model, before.ranks, before.symbols);
        groups++;
        symbols += codes.length;
    }
    for (const bytes of members) {
        assert(bytes instanceof Uint8Array && bytes.length >= 7 && bytes.length <= 0x100000, 'Invalid arithmetic member');
        const total = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength).getUint32(0, true);
        if (total < 2048 || total > 0x100000) continue;
        const state = initialState(bytes, total);
        const model = new Uint32Array(state.object.view.buffer);
        recordOriginalSymbolGroups(state, record, () => {
            for (let i = 314, sum = 0; i > 0; i--) {
                const index = 0x84 / 4 + i;
                model[index] = (model[index] + 1) >>> 1;
                model[0x570 / 4 + i - 1] = sum += model[index];
            }
        });
    }
    return {encoded: Buffer.concat(chunks).toString('base64'), groups, symbols};
}
