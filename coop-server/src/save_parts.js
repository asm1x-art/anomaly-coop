// CRC-32 as zlib's (the engine's save_file.cpp has the same); own, as zlib.crc32 needs Node 22.2
const CRC_TABLE = new Uint32Array(256).map((_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});
export function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

// The parts layout of a game's .scop (the engine's src/xrGame/save_file.h): u32 "XRS2", u32 file version,
// u32 ALIFE_VERSION, u32 stream size, u32 part count, u32 CRC-32 of the table; the table: per part u32 stream bytes,
// u32 packed bytes, u32 CRC-32 of the packed bytes; then the packed parts. Parts are cut between objects by their
// ids, so a part whose objects did not change is byte for byte the one of the save before: storage.js keeps each
// once. The legacy layout (u32 0xffffffff, version, size, one LZO piece) has no parts: kept whole.
export const SAVE_MAGIC = 0x32535258; // "XRS2"
export const SAVE_FILE_VERSION = 1;
const LEGACY_MAGIC = 0xffffffff;
const HEADER = 24;
const ENTRY = 12;

// null: not the parts layout (a legacy save or anything else: kept whole, as before);
// { head, parts: [Buffer] }: head = header + table, head + parts joined = the file;
// { error }: the parts layout, but damaged (sizes or checksums do not fit) or of a newer file version
export function splitSave(file) {
  if (file.length < 8 || file.readUInt32LE(0) !== SAVE_MAGIC) return null;
  if (file.length < HEADER) return { error: 'shorter than its header' };
  const version = file.readUInt32LE(4);
  if (version > SAVE_FILE_VERSION) return { error: `file version ${version}, newer than ${SAVE_FILE_VERSION}` };
  const stream = file.readUInt32LE(12);
  const count = file.readUInt32LE(16);
  const tableEnd = HEADER + count * ENTRY;
  if (count === 0 || tableEnd > file.length) return { error: `${count} parts do not fit` };
  if (crc32(file.subarray(HEADER, tableEnd)) !== file.readUInt32LE(20)) return { error: 'part table checksum' };
  const parts = [];
  let at = tableEnd;
  let streamSum = 0;
  for (let i = 0; i < count; i++) {
    const e = HEADER + i * ENTRY;
    const size = file.readUInt32LE(e + 4);
    if (at + size > file.length) return { error: `part ${i} runs past the end` };
    const part = file.subarray(at, at + size);
    if (crc32(part) !== file.readUInt32LE(e + 8)) return { error: `part ${i} checksum` };
    parts.push(part);
    streamSum += file.readUInt32LE(e);
    at += size;
  }
  if (at !== file.length) return { error: `${file.length - at} bytes after the last part` };
  if (streamSum !== stream) return { error: 'parts do not add up to the stream size' };
  return { head: file.subarray(0, tableEnd), parts };
}

// what a world file is, for the log: 'parts' | 'legacy' | 'unknown'
export function saveLayout(file) {
  if (file.length >= 8 && file.readUInt32LE(0) === SAVE_MAGIC) return 'parts';
  if (file.length >= 8 && file.readUInt32LE(0) === LEGACY_MAGIC) return 'legacy';
  return 'unknown';
}
