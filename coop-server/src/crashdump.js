// Windows mini dumps (.mdmp) of the game, read without dependencies: what crashed, where, and the crashed
// thread's call stack. The game writes them (src/xrCore/xrDebugNew.cpp save_mini_dump) with a comment stream:
// "build=<id>\ntime=<local time, as the kept logs are named>\nreason=<the error text>".
// The stack is unwound as Windows does on x64: by the unwind data (.pdata/.xdata) of the module's image, which the
// symbol store (symbols.js) has for our builds; through a module without its image (Windows' own DLLs) the stack
// is scanned for return addresses, and unwinding goes on from the first one in a module we know.

const STREAM = { THREADS: 3, MODULES: 4, MEMORY: 5, EXCEPTION: 6, SYSTEM: 7, COMMENT_A: 10 };
const MAX_FRAMES = 64;

// the "exception" of a dump written for R_ASSERT/FATAL/...: xrDebugNew.cpp FATAL_ERROR_CODE
export const FATAL_ERROR_CODE = 0xe0000f01;

const EXCEPTION_NAMES = {
  0xc0000005: 'access violation',
  0xc00000fd: 'stack overflow',
  0xc0000094: 'integer divide by zero',
  0xc000001d: 'illegal instruction',
  0xc0000409: 'stack buffer overrun (fast fail)',
  0xc0000374: 'heap corruption',
  0xc0000006: 'in-page error',
  0xc0000096: 'privileged instruction',
  0xc000008e: 'float divide by zero',
  0x80000003: 'breakpoint',
  0xe06d7363: 'C++ exception',
  [FATAL_ERROR_CODE]: 'fatal error (R_ASSERT/FATAL)',
};

export function exceptionName(code) {
  return EXCEPTION_NAMES[code] ?? 'exception';
}

export const hex = (n, width = 0) => n.toString(16).padStart(width, '0');

function utf16String(buf, rva) {
  if (rva + 4 > buf.length) return '';
  const length = buf.readUInt32LE(rva);
  return buf.toString('utf16le', rva + 4, Math.min(buf.length, rva + 4 + length));
}

function guidString(buf, at) {
  return (hex(buf.readUInt32LE(at), 8) + hex(buf.readUInt16LE(at + 4), 4) + hex(buf.readUInt16LE(at + 6), 4) +
    buf.subarray(at + 8, at + 16).toString('hex')).toUpperCase();
}

// a CodeView "RSDS" record (a module's PDB): { guid, age, name, key: the symbol store's <GUID><age> }
export function readCodeView(buf, at, size) {
  if (size < 24 || at + 24 > buf.length || buf.toString('latin1', at, at + 4) !== 'RSDS') return null;
  const guid = guidString(buf, at + 4);
  const age = buf.readUInt32LE(at + 20);
  const end = buf.indexOf(0, at + 24);
  const name = buf.toString('utf8', at + 24, end < 0 || end > at + size ? at + size : end);
  // nameAt, nameRoom: where the name is in buf and the bytes it may take (symbols.js names the PDB anew)
  return { guid, age, name, key: guid + hex(age).toUpperCase(), nameAt: at + 24, nameRoom: size - 24 };
}

// the base name of a Windows or Linux path
export const baseName = (p) => String(p).split(/[\\/]/).pop();

// the symbol store's key of an image: <TimeDateStamp><SizeOfImage>, as Microsoft's symbol servers have it
export const imageKey = (timestamp, size) => (hex(timestamp, 8) + hex(size)).toUpperCase();

// AMD64 CONTEXT: general registers in unwind-code order (rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8..r15), rip
function readContext(buf, at, size) {
  if (!at || size < 256 || at + 256 > buf.length) return null;
  const regs = [];
  for (let i = 0; i < 16; ++i) regs.push(buf.readBigUInt64LE(at + 120 + i * 8));
  return { regs, rip: buf.readBigUInt64LE(at + 248) };
}

export function parseMinidump(buf) {
  if (buf.length < 32 || buf.readUInt32LE(0) !== 0x504d444d) throw new Error('not a mini dump');
  const count = buf.readUInt32LE(8);
  const dirAt = buf.readUInt32LE(12);
  const dump = { time: buf.readUInt32LE(20), modules: [], threads: [], memory: [], comment: {}, exception: null,
    arch: null };
  const streams = new Map();
  for (let i = 0; i < count; ++i) {
    const at = dirAt + i * 12;
    if (at + 12 > buf.length) break;
    streams.set(buf.readUInt32LE(at), { size: buf.readUInt32LE(at + 4), rva: buf.readUInt32LE(at + 8) });
  }
  const s = (type) => streams.get(type);

  if (s(STREAM.SYSTEM)) dump.arch = buf.readUInt16LE(s(STREAM.SYSTEM).rva);

  if (s(STREAM.MODULES)) {
    const { rva } = s(STREAM.MODULES);
    const n = buf.readUInt32LE(rva);
    for (let i = 0; i < n; ++i) {
      const at = rva + 4 + i * 108;
      if (at + 108 > buf.length) break;
      const timestamp = buf.readUInt32LE(at + 16);
      const size = buf.readUInt32LE(at + 8);
      dump.modules.push({
        base: buf.readBigUInt64LE(at),
        size,
        timestamp,
        name: baseName(utf16String(buf, buf.readUInt32LE(at + 20))),
        pdb: readCodeView(buf, buf.readUInt32LE(at + 80), buf.readUInt32LE(at + 76)),
        key: imageKey(timestamp, size),
      });
    }
  }

  const memoryAt = (descAt) => ({
    start: buf.readBigUInt64LE(descAt),
    size: buf.readUInt32LE(descAt + 8),
    rva: buf.readUInt32LE(descAt + 12),
  });
  if (s(STREAM.THREADS)) {
    const { rva } = s(STREAM.THREADS);
    const n = buf.readUInt32LE(rva);
    for (let i = 0; i < n; ++i) {
      const at = rva + 4 + i * 48;
      if (at + 48 > buf.length) break;
      const stack = memoryAt(at + 24);
      dump.threads.push({ id: buf.readUInt32LE(at), stack, context: readContext(buf, buf.readUInt32LE(at + 44), buf.readUInt32LE(at + 40)) });
      dump.memory.push(stack);
    }
  }
  if (s(STREAM.MEMORY)) {
    const { rva } = s(STREAM.MEMORY);
    const n = buf.readUInt32LE(rva);
    for (let i = 0; i < n; ++i) if (rva + 4 + i * 16 + 16 <= buf.length) dump.memory.push(memoryAt(rva + 4 + i * 16));
  }

  if (s(STREAM.EXCEPTION)) {
    const { rva } = s(STREAM.EXCEPTION);
    dump.exception = {
      thread: buf.readUInt32LE(rva),
      code: buf.readUInt32LE(rva + 8),
      address: buf.readBigUInt64LE(rva + 8 + 16),
      context: readContext(buf, buf.readUInt32LE(rva + 164), buf.readUInt32LE(rva + 160)),
    };
    // an access violation says what was touched: [0] read 0 / write 1 / execute 8, [1] the address
    const params = buf.readUInt32LE(rva + 8 + 24);
    if (dump.exception.code === 0xc0000005 && params >= 2) {
      dump.exception.access = buf.readBigUInt64LE(rva + 8 + 32);
      dump.exception.target = buf.readBigUInt64LE(rva + 8 + 40);
    }
  }

  if (s(STREAM.COMMENT_A)) {
    const { rva, size } = s(STREAM.COMMENT_A);
    const text = buf.toString('latin1', rva, rva + size).replace(/\0[\s\S]*$/, '');
    for (const line of text.split('\n')) {
      const eq = line.indexOf('=');
      if (eq > 0 && !(line.slice(0, eq) in dump.comment)) dump.comment[line.slice(0, eq)] = line.slice(eq + 1);
      else if (dump.comment.reason !== undefined) dump.comment.reason += '\n' + line; // the reason's next lines
    }
  }
  dump.read = (address, bytes = 8) => {
    for (const m of dump.memory) {
      if (address >= m.start && address + BigInt(bytes) <= m.start + BigInt(m.size)) {
        const at = m.rva + Number(address - m.start);
        return at + bytes <= buf.length ? buf.readBigUInt64LE(at) : null;
      }
    }
    return null;
  };
  return dump;
}

// A PE image (.exe/.dll) as a file: what the store keys it by and its unwind data
export function readPe(buf) {
  if (buf.length < 64 || buf.toString('latin1', 0, 2) !== 'MZ') throw new Error('not a PE image');
  const pe = buf.readUInt32LE(0x3c);
  if (buf.toString('latin1', pe, pe + 4) !== 'PE\0\0') throw new Error('not a PE image');
  const coff = pe + 4;
  const sections = buf.readUInt16LE(coff + 2);
  const timestamp = buf.readUInt32LE(coff + 4);
  const optSize = buf.readUInt16LE(coff + 16);
  const opt = coff + 20;
  if (buf.readUInt16LE(opt) !== 0x20b) throw new Error('not a 64-bit image');
  const imageBase = buf.readBigUInt64LE(opt + 24);
  const sizeOfImage = buf.readUInt32LE(opt + 56);
  const dirs = buf.readUInt32LE(opt + 108);
  const dir = (i) => (i < dirs ? { rva: buf.readUInt32LE(opt + 112 + i * 8), size: buf.readUInt32LE(opt + 116 + i * 8) } : { rva: 0, size: 0 });
  const table = [];
  for (let i = 0; i < sections; ++i) {
    const at = opt + optSize + i * 40;
    table.push({
      name: buf.toString('latin1', at, at + 8).replace(/\0+$/, ''),
      vsize: buf.readUInt32LE(at + 8), rva: buf.readUInt32LE(at + 12),
      rawSize: buf.readUInt32LE(at + 16), raw: buf.readUInt32LE(at + 20),
      code: (buf.readUInt32LE(at + 36) & 0x20000000) !== 0, // IMAGE_SCN_MEM_EXECUTE
    });
  }
  const offset = (rva) => {
    for (const sec of table) {
      if (rva >= sec.rva && rva < sec.rva + Math.max(sec.vsize, sec.rawSize)) {
        const off = sec.raw + (rva - sec.rva);
        return rva - sec.rva < sec.rawSize && off < buf.length ? off : -1;
      }
    }
    return -1;
  };
  // the PDB the image was linked with (debug directory, CodeView entry)
  let pdb = null;
  const debug = dir(6);
  for (let at = offset(debug.rva), n = 0; at >= 0 && n < debug.size / 28; ++n, at += 28) {
    if (buf.readUInt32LE(at + 12) === 2) pdb = readCodeView(buf, buf.readUInt32LE(at + 24), buf.readUInt32LE(at + 16));
  }
  const pdata = dir(3);
  const pdataAt = offset(pdata.rva);
  const functions = pdataAt >= 0 ? Math.floor(pdata.size / 12) : 0;
  const isCode = (rva) => table.some((sec) => sec.code && rva >= sec.rva && rva < sec.rva + sec.vsize);
  // the RUNTIME_FUNCTION covering rva: { begin, end, unwind } or null (a leaf function)
  const lookup = (rva) => {
    let lo = 0;
    let hi = functions - 1;
    while (lo <= hi) {
      const mid = (lo + hi) >> 1;
      const at = pdataAt + mid * 12;
      const begin = buf.readUInt32LE(at);
      if (rva < begin) hi = mid - 1;
      else if (rva >= buf.readUInt32LE(at + 4)) lo = mid + 1;
      else return { begin, end: buf.readUInt32LE(at + 4), unwind: buf.readUInt32LE(at + 8) };
    }
    return null;
  };
  return { timestamp, sizeOfImage, imageBase, key: imageKey(timestamp, sizeOfImage), pdb, offset, lookup, isCode, buf };
}

// slots an unwind code takes (as Wine and LLVM count them)
function codeSlots(op, info) {
  switch (op) {
    case 1: return info === 0 ? 2 : 3; // ALLOC_LARGE
    case 4: case 6: case 8: return 2;  // SAVE_NONVOL, EPILOG (v2) / SAVE_XMM, SAVE_XMM128
    case 5: case 7: case 9: return 3;  // the _FAR ones
    default: return 1;
  }
}

// One frame back, as RtlVirtualUnwind does it (no epilog detection: only the crashing frame could be in one).
// regs: the 16 general registers (BigInt), changed in place; returns the caller's rip, or null if it can't.
function unwindFrame(image, rva, regs, read) {
  const RSP = 4;
  let fn = image.lookup(rva);
  if (!fn) {
    // a leaf function: the return address is right at rsp
    const rip = read(regs[RSP]);
    regs[RSP] += 8n;
    return rip;
  }
  let codeOffset = rva - fn.begin;
  let primary = true;
  for (let chain = 0; chain < 32; ++chain) {
    const at = image.offset(fn.unwind);
    if (at < 0) return null;
    const b = image.buf;
    const flags = b[at] >> 3;
    const prolog = b[at + 1];
    const count = b[at + 2];
    const frameReg = b[at + 3] & 15;
    const frameOffset = (b[at + 3] >> 4) * 16;
    let i = 0;
    const code = (k) => ({ offset: b[at + 4 + k * 2], op: b[at + 5 + k * 2] & 15, info: b[at + 5 + k * 2] >> 4 });
    const u16 = (k) => b.readUInt16LE(at + 4 + k * 2);
    const u32 = (k) => b.readUInt32LE(at + 4 + k * 2);
    // in the prolog only what it has done so far is undone
    if (primary && codeOffset < prolog) {
      while (i < count && code(i).offset > codeOffset) i += codeSlots(code(i).op, code(i).info);
    }
    while (i < count) {
      const { op, info } = code(i);
      switch (op) {
        case 0: { // PUSH_NONVOL
          const v = read(regs[RSP]);
          if (v === null) return null;
          regs[info] = v;
          regs[RSP] += 8n;
          break;
        }
        case 1: regs[RSP] += BigInt(info === 0 ? u16(i + 1) * 8 : u32(i + 1)); break;
        case 2: regs[RSP] += BigInt(info * 8 + 8); break;
        case 3: regs[RSP] = regs[frameReg] - BigInt(frameOffset); break;
        case 4: case 5: {
          const v = read(regs[RSP] + BigInt(op === 4 ? u16(i + 1) * 8 : u32(i + 1)));
          if (v === null) return null;
          regs[info] = v;
          break;
        }
        case 10: { // PUSH_MACHFRAME: an interrupt's frame, the rip and rsp are in it
          const base = regs[RSP] + (info ? 8n : 0n);
          const rip = read(base);
          const rsp = read(base + 24n);
          if (rip === null || rsp === null) return null;
          regs[RSP] = rsp;
          return rip;
        }
        default: break; // xmm saves and epilog notes change no general register
      }
      i += codeSlots(op, info);
    }
    if (!(flags & 4)) break; // UNW_FLAG_CHAININFO: the codes of the function this part belongs to follow
    const chained = at + 4 + ((count + 1) & ~1) * 2;
    fn = { begin: b.readUInt32LE(chained), end: b.readUInt32LE(chained + 4), unwind: b.readUInt32LE(chained + 8) };
    primary = false;
    codeOffset = 0;
  }
  const rip = read(regs[RSP]);
  if (rip === null) return null;
  regs[RSP] += 8n;
  return rip;
}

// The crashed thread's call stack: [{ address (BigInt), module (index) or -1, rva, how: 'context'|'unwind'|'scan' }].
// images(module) gives the readPe() of a module's image, or null when the store doesn't have it.
export function walkStack(dump, images = () => null) {
  const ex = dump.exception;
  const context = ex?.context ?? dump.threads.find((t) => t.id === ex?.thread)?.context;
  if (!context) return [];
  const thread = dump.threads.find((t) => t.id === ex.thread);
  const stackEnd = thread ? thread.stack.start + BigInt(thread.stack.size) : null;
  const moduleOf = (address) => dump.modules.findIndex((m) => address >= m.base && address < m.base + BigInt(m.size));
  const frames = [];
  const push = (address, how) => {
    const module = moduleOf(address);
    frames.push({ address, module, rva: module >= 0 ? Number(address - dump.modules[module].base) : null, how });
  };
  const regs = context.regs.slice();
  let rip = context.rip;
  push(rip, 'context');
  const read = (address) => dump.read(address);
  // a return address: in a module, in its code if we have its image, right after a call (not checked)
  const plausible = (address) => {
    const m = moduleOf(address);
    if (m < 0) return false;
    const image = images(dump.modules[m]);
    return !image || image.isCode(Number(address - dump.modules[m].base));
  };
  const scan = () => {
    // from rsp up the stack to the first value that looks like a return address
    for (let at = regs[4]; stackEnd === null || at < stackEnd; at += 8n) {
      const v = read(at);
      if (v === null) return null;
      if (plausible(v)) {
        regs[4] = at + 8n;
        return v;
      }
    }
    return null;
  };
  while (frames.length < MAX_FRAMES) {
    const m = moduleOf(rip);
    const image = m >= 0 ? images(dump.modules[m]) : null;
    const before = regs[4];
    let next = null;
    let how = 'unwind';
    if (image) next = unwindFrame(image, Number(rip - dump.modules[m].base), regs, read);
    if (next === null || !plausible(next) || regs[4] <= before) {
      // no image to unwind by, or unwinding led nowhere: scan from where we are
      regs[4] = before + (image ? 8n : 0n);
      next = scan();
      how = 'scan';
    }
    if (next === null || next === 0n) break;
    rip = next;
    push(rip, how);
  }
  return frames;
}
