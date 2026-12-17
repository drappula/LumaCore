// Extract the single member of a Steam CDN manifest ZIP to a file.
// Usage: node unzip-member.js <archive.zip> <out.manifest>
const fs = require('fs');
const zlib = require('zlib');

const buf = fs.readFileSync(process.argv[2]);
let eocd = -1;
for (let i = buf.length - 22; i >= 0 && i >= buf.length - 65557; i--) {
    if (buf.readUInt32LE(i) === 0x06054b50) { eocd = i; break; }
}
if (eocd < 0) throw new Error('no ZIP end-of-central-directory record');

const count = buf.readUInt16LE(eocd + 10);
let p = buf.readUInt32LE(eocd + 16);
for (let n = 0; n < count; n++) {
    const method = buf.readUInt16LE(p + 10);
    const csize = buf.readUInt32LE(p + 20);
    const nameLen = buf.readUInt16LE(p + 28);
    const extraLen = buf.readUInt16LE(p + 30);
    const commentLen = buf.readUInt16LE(p + 32);
    const offset = buf.readUInt32LE(p + 42);
    const name = buf.toString('utf8', p + 46, p + 46 + nameLen);
    const dataAt = offset + 30 + buf.readUInt16LE(offset + 26) + buf.readUInt16LE(offset + 28);
    const raw = buf.subarray(dataAt, dataAt + csize);
    const out = method === 0 ? raw : zlib.inflateRawSync(raw);
    process.stdout.write(`member=${name} method=${method} size=${out.length} magic=0x${out.readUInt32LE(0).toString(16)}\n`);
    fs.writeFileSync(process.argv[3], out);
    p += 46 + nameLen + extraLen + commentLen;
}
