// Built-in functions that are written in JavaScript today: Array.fromAsync, Iterator.zip and Iterator.zipKeyed.
const a = Array.from({ length: 100 }, (_, i) => i), b = a.map(i => i * 2), c = a.map(i => -i);
bench("builtins: Iterator.zip, 100 items", () => Array.from(Iterator.zip([a, b, c])).length);
bench("builtins: Iterator.zip longest, 100 items", () => Array.from(Iterator.zip([a, b.slice(50)], { mode: "longest" })).length);
bench("builtins: Iterator.zipKeyed, 100 items", () => Array.from(Iterator.zipKeyed({ a, b, c })).length);
bench("builtins: Array.fromAsync, 100 items", () => Array.fromAsync(a));
bench("builtins: Array.fromAsync with a map, 100 items", () => Array.fromAsync(a, x => x + 1));
