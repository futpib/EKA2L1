// Semantic operations for the original arithmetic/LZ resource decoder. These
// helpers have no live CPU binding; callers must establish code and RAM authority.
// Slot counts include condition-failed ARM instructions, but exclude the caller
// BL and import stub. The original unsigned/signed-positive division routines
// share the same quotient tail within this decoder's bounded operand domain.
function unsignedDivisionSlots(quotient) {
    return quotient < 16 ? 16 : quotient < 256 ? 30 : quotient < 0x4000 ? 60 : 84;
}

export function originalDivision(dividend, divisor, signedPositive, previousR3, result) {
    if (!Number.isInteger(dividend) || dividend < 0 || dividend > 0xffffffff
        || !Number.isInteger(divisor) || divisor < 1 || divisor > 0x20000
        || (signedPositive && dividend > 0x7fffffff)) {
        throw new RangeError('Unproved original decoder division operands');
    }
    const quotient = Math.floor(dividend / divisor);
    if (quotient >= 0x100000) throw new RangeError('Unproved original decoder quotient');
    const remainder = dividend - quotient * divisor;
    let slots;
    if (signedPositive) {
        slots = quotient < 2 ? 9 : quotient < 16 ? 20 : quotient < 256 ? 34
            : quotient < 0x4000 ? 64 : 88;
    } else {
        slots = unsignedDivisionSlots(quotient);
    }
    result[0] = quotient;
    result[1] = remainder;
    result[2] = quotient >>> 1;
    result[3] = quotient < 256 ? previousR3 : 0;
    result[4] = ((remainder + (quotient & 3) * divisor) >>> 1) - divisor;
    result[5] = quotient >= 256 ? 0x40000000 : (quotient & 1)
        ? 0x20000000 | (remainder === 0 ? 0x40000000 : 0) : 0x80000000;
    return slots;
}

// Optional, immutable part of the index, generated with the same decoder
// when packaging a known archive. A stream may share a decoded size with
// another stream. The interval value narrows the search. It never replaces
// the full checks in admit().
const symbolGroupSize = 96;
const groupKey = (count, value) => count * 0x20000 + value;

function restoreArithmeticIndex(encoded) {
    if (!encoded || !Uint8Array.fromBase64) return;
    const bytes = Uint8Array.fromBase64(encoded);
    const streams = new Map(), words = new Uint32Array(bytes.buffer, bytes.byteOffset, bytes.length / 4);
    let cursor = 0, previous, lastTotal, lastCount;
    function take(n) {
        const start = cursor * 4;
        cursor += Math.ceil(n / 4);
        if (cursor > words.length) throw Error('Incomplete arithmetic index');
        return bytes.subarray(start, start + n);
    }
    const positions = take(0x4004).toBase64();
    function snapshot(raw) {
        return {raw, model: raw.subarray(0, 2520), ranks: raw.subarray(2520, 3776), symbols: raw.subarray(3776)};
    }
    // The initial frequencies and both directions of the permutation are
    // shared across a run of groups. Replay the promoted rank in bits 22-30
    // to reconstruct each successor, then retain only the character and
    // distance. No emulated CPU or LZ output is involved in this step.
    function advance(before, codes) {
        const raw = before.raw.slice(), model = new Uint32Array(raw.buffer);
        const ranks = 630, symbols = ranks + 314;
        for (let i = 0; i < codes.length; i++) {
            const code = codes[i], rank = code >>> 22, ch = code & 511;
            const from = model[ranks + ch], other = model[symbols + rank - 1];
            if (!rank || rank > from || from > 314 || ch > 313 || other > 313
                || model[symbols + from - 1] !== ch) throw Error('Invalid arithmetic rank');
            model[symbols + from - 1] = other;
            model[symbols + rank - 1] = ch;
            model[ranks + ch] = rank;
            model[ranks + other] = from;
            model[rank]++;
            codes[i] = code & 0x3fffff;
        }
        for (let i = 314, sum = 0; i > 0; --i) model[314 + i] = sum += model[i];
        return snapshot(raw);
    }
    while (cursor < words.length) {
        const total = words[cursor++], count = words[cursor++];
        const low = words[cursor++], high = words[cursor++], value = words[cursor++];
        const mask = words[cursor++], byte = words[cursor++], length = words[cursor++];
        const written = words[cursor++], n = words[cursor++];
        const after = {cost: words[cursor++], low: words[cursor++], high: words[cursor++], value: words[cursor++],
            mask: words[cursor++], byte: words[cursor++], model: words[cursor++] | 0, r1: words[cursor++] | 0, ip: words[cursor++]};
        const first = words[cursor++];
        if (!n || n > symbolGroupSize || count >= written || written >= total || !after.cost
            || (!first && (total !== lastTotal || count !== lastCount))) throw Error('Invalid arithmetic group');
        const codes = words.subarray(cursor, cursor + n);
        cursor += n;
        const data = take(length).toBase64();
        const before = first ? snapshot(take(5032)) : previous;
        const next = advance(before, codes);
        previous = next;
        lastTotal = total;
        lastCount = written;
        let stream = streams.get(total);
        if (!stream) {
            stream = {positions, groups: new Map(), end: total};
            streams.set(total, stream);
        }
        stream.groups.set(groupKey(count, value), {low, high, value, mask, byte, length, written, after, codes, data, before, next});
    }
    if (cursor * 4 !== bytes.length) throw Error('Incomplete arithmetic index');
    return streams;
}

function arithmeticViews(view) {
    const part = (start, end) => new Uint8Array(view.buffer, view.byteOffset + start, end - start);
    const model = part(0x84, 0xa5c), positions = part(0xa5c, 0x4a60);
    // The rank-to-character table is one-based. Do not compare or
    // write the unused word at 0x4f48, which can vary across allocations.
    const ranks = part(0x4a60, 0x4f48), symbols = part(0x4f4c, 0x5434);
    function snapshot() {
        return {model: model.slice(), ranks: ranks.slice(), symbols: symbols.slice()};
    }
    return {model, ranks, symbols, positions, snapshot};
}

// A later level can contain another copy of an earlier resource. Memoize
// groups of complete arithmetic decisions per emulator. Each lookup still
// checks the live interval, bit buffer, full model and every input byte.
// The output and LZ history do not enter this cache.
function createArithmeticIndex(maximum, stats, encoded) {
    if (!Uint8Array.prototype.toBase64) return;
    const streams = new Map(), prepared = restoreArithmeticIndex(encoded);
    let used = 0;
    function charge(stream, bytes) {
        stream.size += bytes;
        used += bytes;
        while (used > maximum && streams.size) {
            const first = streams.values().next().value;
            used -= first.size;
            streams.delete(first.total);
        }
    }
    return function bind(view, input) {
        const {model, ranks, symbols, positions, snapshot} = arithmeticViews(view);
        function select(total, count) {
            if (total < 2048 || total > 0x100000) return;
            const fixed = prepared?.get(total);
            if (fixed) return fixed.positions === positions.toBase64() ? fixed : undefined;
            let stream = streams.get(total);
            if (!stream) {
                if (count > 1024) return;
                stream = {total, positions: positions.toBase64(), groups: new Map(), end: 0, size: 0};
                streams.set(total, stream);
                charge(stream, 512 + 2 * stream.positions.length);
            } else {
                if (stream.positions !== positions.toBase64()) return;
                streams.delete(total);
                streams.set(total, stream);
            }
            return stream;
        }
        function save(stream, group, codes, length, end, written, after) {
            if (length < 10 || !streams.has(stream.total)) return;
            const n = end - group.cursor, start = group.cursor - input.base;
            if (start < 0 || n < 0 || start + n > input.bytes.length) return;
            group.codes = codes.slice(0, length);
            const bytes = input.bytes.subarray(start, start + n);
            group.data = bytes.toBase64();
            group.length = n;
            group.next = snapshot();
            group.after = after;
            group.written = written;
            stream.end = written;
            stream.groups.set(groupKey(group.count, group.value), group);
            // Adjacent groups share a model. Budget 5 KiB per snapshot,
            // plus the encoded input, packed symbols and record overhead.
            charge(stream, (group.first ? 10240 : 5120) + 1024 + group.data.length * 2 + group.codes.byteLength);
            if (stats) stats.recorded += length;
            return group.next;
        }
        function admit(group, cursor, previous) {
            const start = cursor - input.base;
            if (start < 0 || start + group.length > input.bytes.length
                || input.bytes.subarray(start, start + group.length).toBase64() !== group.data) return false;
            // Within this synchronous call only, the previous group can
            // prove the initial model of its immediate successor.
            if (previous !== group.before && (model.toBase64() !== group.before.model.toBase64()
                || ranks.toBase64() !== group.before.ranks.toBase64()
                || symbols.toBase64() !== group.before.symbols.toBase64())) return false;
            model.set(group.next.model);
            ranks.set(group.next.ranks);
            symbols.set(group.next.symbols);
            if (stats) stats.reused += group.codes.length;
            return true;
        }
        return {select, snapshot, save, admit};
    };
}

// Decode from the mode-0 loop head back to the same PC. A standalone
// step handles one symbol. The bridge can authorize more in one timer window.
// Initialization, rescaling, final flush and short budgets remain original.
// Views describe already-proved contiguous normal RAM, not a virtual-memory
// resolver. Preview reads have no externally observable memory callbacks.
export function createOriginalSymbolStep(options) {
    return createSymbolStep(options, null);
}

function createSymbolStep({registers, object, input, output, stack, codeBase, continuous = false}, cache, preparation) {
    const r = registers, o = object.view, s = stack.view;
    const decline = Symbol();
    // The frequency walk and cumulative updates visit up to 314 words
    // per symbol. Use native indexing only for a complete aligned model.
    const little = new Uint8Array(new Uint16Array([1]).buffer)[0];
    const model = little && !(o.byteOffset & 3) && o.byteLength >= 0x5434
        ? new Uint32Array(o.buffer, o.byteOffset, 0x5434 / 4) : null;
    const word = model ? offset => model[offset >>> 2] : offset => o.getUint32(offset, true);
    const setWord = model ? (offset, value) => { model[offset >>> 2] = value; }
        : (offset, value) => o.setUint32(offset, value >>> 0, true);
    const history = o.byteLength >= 0x6434 ? new Uint8Array(o.buffer, o.byteOffset + 0x5434, 4096) : null;
    const stackWord = address => s.getUint32(address - stack.base, true);
    const setStackWord = (address, value) => s.setUint32(address - stack.base, value >>> 0, true);
    const saved = new Uint32Array(13);
    const residue = new Uint8Array(saved.buffer), stackBytes = new Uint8Array(s.buffer, s.byteOffset, s.byteLength);
    const readInput = address => {
        const index = address - input.base;
        if (index < 0 || index >= input.bytes.length) throw decline;
        return input.bytes[index];
    };
    // Each call starts from the live model. Reuse the arithmetic helpers
    // within the admitted budget. Recheck all saved inputs on reentry.
    let low, high, value, mask, byte, cursor, cost, lastR1, lastIp, limit;
    // The initial interval is unsigned and the updates use integer
    // quotients. Check the interval bounds before every normalization.
    const validInterval = () => low < high && high <= 0x20000 && value >= low && value < high;
    // These divisors are either positive integer interval lengths or
    // unsigned model words. Only the last position division leaves a
    // remainder and IP visible outside the original subroutines.
    const divide = (a, b, position = false) => {
        if (b < 1 || b > 0x20000) throw decline;
        const q = ((a >>> 0) / b) >>> 0;
        if (q >= 0x100000) throw decline;
        cost += 1 + unsignedDivisionSlots(q);
        if (cost > limit) throw decline;
        if (position) {
            lastR1 = (a >>> 0) - q * b;
            lastIp = (((lastR1 + (q & 3) * b) >>> 1) - b) >>> 0;
        }
        return q;
    };
    // Each rank increments a prefix of the cumulative table. Defer complete
    // groups of 16 words and include the outstanding increments on reads.
    // No guest code runs until the table is materialized below.
    const pending = continuous && model ? new Uint32Array(20) : null;
    const cumulative = i => pending ? (model[0x570 / 4 + i] + pending[i >>> 4]) >>> 0 : word(0x570 + i * 4);
    const search = (offset, maximum, scaled) => {
        let lo = 1, hi = maximum, iterations = 0;
        // Keep the pending prefix lookup inside the rank search.
        // Position searches only need the original cumulative counts.
        if (pending && offset === 0x570) {
            while (lo < hi) {
                const mid = (lo + hi) >>> 1;
                if (((model[0x570 / 4 + mid] + pending[mid >>> 4]) >>> 0) > scaled) lo = mid + 1;
                else hi = mid;
                iterations++;
            }
        } else {
            while (lo < hi) {
                const mid = (lo + hi) >>> 1;
                if ((model ? model[(offset >>> 2) + mid] : word(offset + mid * 4)) > scaled) lo = mid + 1;
                else hi = mid;
                iterations++;
            }
        }
        cost += 6 + iterations * 9;
        return lo;
    };
    const normalize = () => {
        let times = 0;
        if (!validInterval()) throw decline;
        for (;;) {
            if (times > 32 || cost > limit) throw decline;
            if (low >= 0x10000) {
                low -= 0x10000; high -= 0x10000; value -= 0x10000; cost += 34;
            } else if (low >= 0x8000 && high <= 0x18000) {
                low -= 0x8000; high -= 0x8000; value -= 0x8000; cost += 42;
            } else if (high <= 0x10000) cost += 38;
            else { cost += low < 0x8000 ? 11 : 13; break; }
            mask >>>= 1;
            if (!mask) { byte = readInput(cursor++); mask = 128; }
            low *= 2; high *= 2; value = value * 2 + ((byte & mask) ? 1 : 0); times++;
        }
        return times;
    };
    const index = cache && model && cache(o, input);
    const codes = index && new Uint32Array(symbolGroupSize);
    function flush() {
        // Prefix updates cannot leave gaps. Only complete groups are pending.
        if (pending) {
            for (let group = 0; pending[group]; group++) {
                const increment = pending[group], start = 0x570 / 4 + group * 16;
                for (let i = start; i < start + 16; i++) model[i] += increment;
                pending[group] = 0;
            }
        }
    }
    return function step(budget) {
        if (!history || !Number.isSafeInteger(budget) || budget < 0 || budget > 0xffffffff
            || r[11] - 0x38 < stack.base || r[11] > stack.base + s.byteLength
            || r[13] - 52 < stack.base || r[6] > 4095) return 0;
        const base = object.base, fp = r[11], sp = r[13], total = word(0x74);
        let count = stackWord(fp - 0x38), sum = word(0x570);
        if (r[15] !== codeBase + 0x9768 || r[7] !== base || fp - sp !== 60
            || stackWord(fp - 0x34) !== 0 || count >= total || count !== word(0x60)
            || word(0x4c) !== base + 0x84 || word(0x50) !== base + 0x570
            || word(0x54) !== base + 0xa5c || word(0x58) !== base + 0x4a60
            || word(0x5c) !== base + 0x4f48 || word(0x48) !== base + 0x5434
            || word(0x68) !== output.base || !sum || sum > (preparation?.rescale ? 0x7fff : 0x7ffe)) return 0;
        low = word(0x78); high = word(0x7c); value = word(0x80);
        mask = word(0x6c); byte = word(0x70); cursor = word(0x64);
        if (!validInterval()) return 0;

        // Preview changes the arithmetic registers. Save their last accepted
        // values separately so a short budget or input span can stop mid-run.
        let committedLow, committedHigh, committedValue, committedMask, committedByte, committedCursor;
        let charged = 0, ring = r[6], last = r[4], match;
        let pair = s.getUint8(fp - 0x2d - stack.base);
        // Copy through the live history, including overlapping matches.
        // Only the last symbol in a memoized group leaves a visible spill.
        function expand(character, distance, spill) {
            const length = distance ? character - 253 : 1, start = (ring - distance) >>> 0;
            if (spill) {
                match = distance !== 0;
                saved[1] = character; saved[3] = match ? character : last;
                saved[4] = r[5]; saved[5] = ring; saved[7] = r[8]; saved[8] = r[10];
            }
            if (distance) {
                r[0] = start; r[5] = start & 4095; r[8] = length; r[9] = base + 0x5434; r[10] = length;
            } else r[0] = character;
            for (let i = 0; i < length; i++) {
                last = distance ? history[(start + i) & 4095] : character;
                if (count & 1) {
                    output.bytes[count - 1] = pair;
                    output.bytes[count] = last;
                } else pair = last;
                history[ring] = last; ring = (ring + 1) & 4095; count++;
            }
        }
        const stream = index && budget >= 10000 && index.select(total, count);
        const writing = stream && count >= stream.end;
        let group, previous, used = 0, residue4, residue1;
        function saveGroup() {
            flush();
            const after = {cost: charged - group.initial, low: committedLow, high: committedHigh, value: committedValue,
                mask: committedMask, byte: committedByte, model: residue4, r1: residue1, ip: r[12]};
            previous = index.save(stream, group, codes, used, committedCursor, count, after);
            group = null;
            used = 0;
        }
        try {
            do {
                if (stream && !writing) {
                    const hit = stream.groups.get(groupKey(count, value));
                    if (hit && hit.after.cost <= budget - charged && hit.written <= output.bytes.length
                        && hit.low === low && hit.high === high && hit.value === value && hit.mask === mask && hit.byte === byte) {
                        flush();
                        if (index.admit(hit, cursor, previous)) {
                            const {codes, after} = hit;
                            previous = hit.next;
                            charged += after.cost;
                            sum += codes.length;
                            committedLow = low = after.low;
                            committedHigh = high = after.high;
                            committedValue = value = after.value;
                            committedMask = mask = after.mask;
                            committedByte = byte = after.byte;
                            committedCursor = cursor += hit.length;
                            saved[0] = after.model < 0 ? base + 0x570 : after.model;
                            r[1] = after.r1 < 0 ? base - after.r1 : after.r1;
                            r[12] = after.ip;
                            for (let i = 0; i < codes.length; i++) {
                                const code = codes[i];
                                expand(code & 511, code >>> 9, i === codes.length - 1);
                            }
                            continue;
                        }
                    }
                    previous = null;
                }
                if (writing && !group) {
                    group = {count, low, high, value, mask, byte, cursor, initial: charged,
                        first: !previous, before: previous || index.snapshot()};
                }
                const range = high - low;
                limit = budget - charged;
                cost = 43;
                const scaled = divide((value - low + 1) * sum - 1, range);
                const symbol = search(0x570, 314, scaled), symbolCharacter = word(0x4f48 + symbol * 4);
                let frequency = word(0x84 + symbol * 4);
                if (symbolCharacter > 313 || !frequency) break;
                high = low + divide(range * cumulative(symbol - 1), sum);
                low += divide(range * cumulative(symbol), sum);
                const normalizations = normalize();
                const savedModelR4 = normalizations ? value : base + 0x570;
                // Only the offline scratch decoder can cross a rescale.
                // The guest executes this symbol in the original routine.
                if (sum === 0x7fff) {
                    preparation.rescale();
                    frequency = word(0x84 + symbol * 4);
                    sum = word(0x570);
                }
                let rank = symbol;
                if (model) {
                    while (rank > 0 && model[0x84 / 4 + rank - 1] === frequency) rank--;
                } else {
                    while (rank > 0 && word(0x84 + (rank - 1) * 4) === frequency) rank--;
                }
                if (rank < 1) break;
                const ties = symbol - rank, swapped = rank < symbol;
                const otherCharacter = swapped ? word(0x4f48 + rank * 4) : 0;
                if (otherCharacter > 313) break;
                cost += 23 + ties * 6 + (swapped ? 8 : 0) + rank * 5;
                let finalR1 = swapped ? symbolCharacter : base + 0x84 + symbol * 4;
                let finalIp = 0xffffffff;
                let length = 1, distance = 0;
                if (symbolCharacter >= 256) {
                    const positionRange = high - low, positionTotal = word(0xa5c);
                    cost += 38;
                    const positionScaled = divide((value - low + 1) * positionTotal - 1, positionRange);
                    const position = search(0xa5c, 4096, positionScaled) - 1;
                    high = low + divide(positionRange * word(0xa5c + position * 4), positionTotal);
                    low += divide(positionRange * word(0xa5c + (position + 1) * 4), positionTotal, true);
                    const positionNormalizations = normalize();
                    finalR1 = positionNormalizations ? mask : lastR1;
                    finalIp = lastIp;
                    distance = position + 1;
                    length = symbolCharacter - 253;
                    const odd = (length >>> 1) + ((count & 1) && (length & 1) ? 1 : 0);
                    cost += 19 + length * 25 + odd * 5;
                } else cost += (count & 1) ? 31 : 26;
                if (count + length >= total || cost > limit || count + length > output.bytes.length) break;

                if (swapped) {
                    const other = otherCharacter;
                    setWord(0x4f48 + rank * 4, symbolCharacter); setWord(0x4f48 + symbol * 4, other);
                    setWord(0x4a60 + other * 4, symbol); setWord(0x4a60 + symbolCharacter * 4, rank);
                }
                setWord(0x84 + rank * 4, frequency + 1);
                if (model) {
                    const groups = pending ? rank >>> 4 : 0;
                    for (let i = 0; i < groups; i++) pending[i]++;
                    for (let i = 0x570 / 4 + rank - 1; i >= 0x570 / 4 + groups * 16; i--) model[i]++;
                } else {
                    for (let i = rank - 1; i >= 0; i--) setWord(0x570 + i * 4, word(0x570 + i * 4) + 1);
                }

                committedLow = low; committedHigh = high; committedValue = value;
                committedMask = mask; committedByte = byte; committedCursor = cursor;
                saved[0] = savedModelR4;
                expand(symbolCharacter, distance, true);
                r[1] = finalR1; r[12] = finalIp;
                charged += cost;
                sum++;
                if (group) {
                    codes[used++] = symbolCharacter | (distance << 9) | (preparation ? rank << 22 : 0);
                    // Encode addresses relative to the current object.
                    residue4 = normalizations ? savedModelR4 : -1;
                    residue1 = match || swapped ? finalR1 : -(0x84 + symbol * 4);
                    if (used === codes.length) saveGroup();
                }
            } while (continuous && charged < budget && sum <= 0x7ffe);
        } catch (error) {
            if (error !== decline) throw error;
        }
        if (!charged) return 0;
        if (used) saveGroup();
        flush();
        setWord(0x78, committedLow); setWord(0x7c, committedHigh); setWord(0x80, committedValue);
        setWord(0x6c, committedMask); setWord(0x70, committedByte); setWord(0x64, committedCursor);
        setWord(0x60, count); setStackWord(fp - 0x38, count);
        s.setUint8(fp - 0x2d - stack.base, pair);

        // Only the last complete callee's stack residue is visible on return.
        saved[2] = codeBase + (match ? 0x949c : 0x9444);
        saved[6] = r[7]; saved[9] = fp; saved[10] = sp;
        saved[11] = codeBase + (match ? 0x9854 : 0x9770); saved[12] = codeBase + (match ? 0x9458 : 0x9334);
        if (little) stackBytes.set(residue, sp - 52 - stack.base);
        else for (let i = 0; i < saved.length; i++) setStackWord(sp - 52 + i * 4, saved[i]);
        r[2] = count; r[3] = total; r[4] = last; r[6] = ring;
        r[14] = match ? count - 1 : count;
        r[16] = (r[16] & 0x0fffffff) | 0x20000000;
        return charged;
    };
}

// Packaging supplies private scratch views and consumes the groups in order.
// Do not record the rescale symbol, whose guest instruction count differs.
export function recordOriginalSymbolGroups(options, record, rescale) {
    function recorder(view, input) {
        const {positions, snapshot} = arithmeticViews(view);
        return {
            select: total => ({total, positions, end: 0}),
            snapshot,
            save(stream, group, codes, length, end, written, after) {
                const data = input.bytes.subarray(group.cursor - input.base, end - input.base);
                const next = snapshot();
                record(stream, {...group, codes: codes.slice(0, length), data, next, written, after});
                return next;
            }
        };
    }
    const batch = createSymbolStep({...options, continuous: true}, recorder, {record});
    const boundary = createSymbolStep({...options, continuous: false}, null, {rescale});
    while (batch(0x7fffffff) && options.object.view.getUint32(0x570, true) === 0x7fff) {
        if (!boundary(0x7fffffff)) break;
    }
}

// The native selected-entry bridge supplies actual CPU geometry and authenticated
// MMU spans. No guest virtual address is interpreted as a host pointer here.
export function createOriginalSymbolFactory(entries, encoded) {
    return function configure({geometry, heap, resolve, diagnostics = false, continuous, window}) {
        if (!Array.isArray(geometry) || geometry.length !== 8 || typeof heap !== 'function'
            || typeof resolve !== 'function') throw new TypeError('Original semantic memory authority');
        const [size, reg, cpsr, n, z, c, v, t] = geometry;
        if (geometry.some(value => !Number.isSafeInteger(value) || value < 0 || value > 0xffffffff)
            || reg + 64 > size || [cpsr, n, z, c, v, t].some(offset => (offset & 3) || offset + 4 > size)
            || (reg & 3)) throw new TypeError('Original semantic CPU geometry');
        const overlap = (a, an, b, bn) => a < b + bn && b < a + an;
        const stats = diagnostics ? {contexts: 0, inputSpans: 0, recorded: 0, reused: 0} : null;
        const cache = continuous && createArithmeticIndex(36 * 1024 * 1024, stats, encoded);
        return {abi: 'original-resource-symbol-v1', stats, entries: entries.map(row => {
            const registers = new Uint32Array(17);
            let cached = null;
            function execute(cpu, budget, generation, asid, mappingLow, mappingHigh) {
                const buffer = heap().buffer, words = new Uint32Array(buffer), ri = (cpu + reg) >>> 2;
                if (!Number.isInteger(cpu) || cpu <= 0 || (cpu & 3) || cpu + size > buffer.byteLength) return 0;
                const objectAddress = words[ri + 7], fp = words[ri + 11], sp = words[ri + 13];
                if (fp - sp !== 60 || sp < 64 || sp > 0xffffff7f || objectAddress > 0xffff9b8f) return 0;
                let candidate = cached;
                if (!candidate || candidate.buffer !== buffer || candidate.cpu !== cpu || candidate.generation !== generation
                    || candidate.asid !== asid || candidate.mappingLow !== mappingLow || candidate.mappingHigh !== mappingHigh
                    || candidate.objectAddress !== objectAddress || candidate.fp !== fp || candidate.sp !== sp) candidate = null;
                if (candidate && (candidate.object.view.getUint32(0x68, true) !== candidate.output.base
                    || candidate.object.view.getUint32(0x74, true) !== candidate.total)) candidate = null;
                const span = (address, bytes, write) => {
                    if (!Number.isSafeInteger(bytes) || bytes <= 0 || bytes > 0xffffffff || address + bytes > 0x100000000) return 0;
                    const host = resolve(cpu, address, bytes, write ? 1 : 0) >>> 0;
                    return host && host + bytes <= buffer.byteLength ? host : 0;
                };
                if (!candidate) {
                    if (stats) stats.contexts++;
                    const objectHost = span(objectAddress, 0x6470, true);
                    if (!objectHost) return 0;
                    const object = {base: objectAddress, view: new DataView(buffer, objectHost, 0x6470)};
                    const outputAddress = object.view.getUint32(0x68, true), total = object.view.getUint32(0x74, true);
                    const outputHost = span(outputAddress, total, true), stackAddress = sp - 64, stackHost = span(stackAddress, 128, true);
                    if (!outputHost || !stackHost || overlap(objectHost, 0x6470, outputHost, total)
                        || overlap(objectHost, 0x6470, stackHost, 128) || overlap(outputHost, total, stackHost, 128)) return 0;
                    const input = {base: 0, bytes: new Uint8Array(0)}, output = {base: outputAddress, bytes: new Uint8Array(buffer, outputHost, total)};
                    const stack = {base: stackAddress, view: new DataView(buffer, stackHost, 128)};
                    candidate = {buffer, cpu, generation, asid, mappingLow, mappingHigh, objectAddress, fp, sp,
                        object, output, input, total, objectHost, outputHost, stackHost,
                        step: createSymbolStep({registers, object, input, output, stack, codeBase: row.codeBase, continuous}, cache)};
                }
                const cursor = candidate.object.view.getUint32(0x64, true);
                if (cursor < candidate.input.base || cursor + 8 > candidate.input.base + candidate.input.bytes.length) {
                    if (stats) stats.inputSpans++;
                    let bytes = Math.min(continuous ? 4096 : 64, 4096 - (cursor & 4095));
                    const inputHost = span(cursor, bytes, false);
                    if (!inputHost) return 0;
                    // A mapped page can contain other decoder allocations.
                    // Stop before the first writable byte, even across aliases.
                    if (inputHost < candidate.objectHost + 0x6470) bytes = Math.min(bytes, candidate.objectHost - inputHost);
                    if (inputHost < candidate.outputHost + candidate.total) bytes = Math.min(bytes, candidate.outputHost - inputHost);
                    if (inputHost < candidate.stackHost + 128) bytes = Math.min(bytes, candidate.stackHost - inputHost);
                    if (bytes <= 0) return 0;
                    candidate.input.base = cursor; candidate.input.bytes = new Uint8Array(buffer, inputHost, bytes);
                }
                cached = candidate;
                registers.set(words.subarray(ri, ri + 16)); registers[16] = words[(cpu + cpsr) >>> 2];
                // A stable input span can serve more symbols until the next
                // timer. step() admits each symbol before changing memory.
                if (continuous) budget = Math.max(budget, window(cpu));
                const count = candidate.step(budget);
                if (!count) return 0;
                words.set(registers.subarray(0, 16), ri);
                const flags = registers[16]; words[(cpu + cpsr) >>> 2] = flags;
                words[(cpu + n) >>> 2] = flags >>> 31; words[(cpu + z) >>> 2] = (flags >>> 30) & 1;
                words[(cpu + c) >>> 2] = (flags >>> 29) & 1; words[(cpu + v) >>> 2] = (flags >>> 28) & 1;
                words[(cpu + t) >>> 2] = (flags >>> 5) & 1;
                return count;
            }
            return {asid: row.asid, pc: row.pc, words: row.words, sources: row.sources, execute};
        })};
    };
}
