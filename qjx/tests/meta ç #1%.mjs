const m = import.meta, f = m.path;
console.log(m.url.startsWith("file:///"), m.url.endsWith("/meta%20%C3%A7%20%231%25.mjs"), f === m.filename, m.dir === m.dirname, m.file, f.endsWith(m.file), f.startsWith(m.dir), f.length - m.dir.length - m.file.length, m.main, Object.keys(m).length);
