// Regular expressions: the searches that a faster start of match and simpler paths would speed up.
// The text is the same on every run: words from a fixed list, with numbers and e-mail-like tokens.
const words = "lorem ipsum dolor sit amet consectetur adipiscing elit sed do eiusmod tempor incididunt ut labore et dolore magna aliqua".split(" ");
let seed = 1; const rand = n => (seed = (seed * 1103515245 + 12345) % 2147483648) % n;
const parts = [];
for (let i = 0; i < 40000; i++) {
  const r = rand(20);
  parts.push(r === 0 ? `user${rand(1000)}@host${rand(50)}.example` : r === 1 ? String(rand(100000)) : words[rand(words.length)]);
}
const text = parts.join(" "), small = text.slice(0, 2000), lines = text.match(/.{1,80}(\s|$)/g);
const needle = text.slice(text.length - 40, text.length - 20);

const nearEnd = new RegExp(needle.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"));
bench("regexp: literal near the end", () => nearEnd.test(text));
bench("regexp: literal, no match", () => /zzzzqqqq/.test(text));
bench("regexp: case-insensitive word", () => /MAGNA\s+ALIQUA\s+zz/i.test(text));
bench("regexp: alternation, global", () => text.match(/\b(?:dolor|tempor|labore)\b/g).length);
bench("regexp: digits, global", () => text.match(/\d+/g).length);
bench("regexp: e-mail-like, global", () => text.match(/[\w.]+@[\w-]+\.[a-z]{2,}/g).length);
bench("regexp: replace all", () => small.replace(/[aeiou]/g, "_").length);
bench("regexp: split", () => text.split(/\s+/).length);
bench("regexp: sticky tokenizer", () => {
  const re = /\s*(?:([A-Za-z_]\w*)|(\d+)|(@)|(\.))/y; let n = 0; re.lastIndex = 0;
  while (re.lastIndex < small.length && re.exec(small)) n++;
  return n;
});
bench("regexp: per line", () => { let n = 0; for (const l of lines) if (/^\s*\w+\s+\d/.test(l)) n++; return n; });
bench("regexp: unicode property", () => small.match(/\p{L}+/gu).length);
bench("regexp: compile", () => new RegExp("(\\w+)@(\\w+)\\.(com|org|net)" + rand(1e6), "g"));
