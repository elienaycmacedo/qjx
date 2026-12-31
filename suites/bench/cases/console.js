// The global console, in C (source/runner/console.c), and util.inspect, in JavaScript (source/runner/inspect.js).
// run.js sends the standard output of this case to a file it throws away.
const flat = { id: 42, name: "Wirch", ok: true, ratio: 0.5 };
const nested = { list: [1, 2, 3, { deep: [4, 5, { deeper: "x" }] }], map: new Map([["a", 1], ["b", 2]]), set: new Set([1, 2]), date: new Date(0), re: /x+/g };
bench("console: log a string", () => console.log("hello world"));
bench("console: log numbers and a string", () => console.log("line", 1, 2.5, true));
bench("console: log a flat object", () => console.log(flat));
bench("console: log a nested object", () => console.log(nested));
bench("console: log 100-item array", () => console.log(Array.from({ length: 100 }, (_, i) => i)));
bench("console: format with %s %d %o", () => console.log("%s is %d years, %o", "x", 42, flat));
// console.Console formats with util.inspect (source/runner/inspect.js). Its stream here keeps nothing; as in
// Node, a stream needs the listener methods too.
const sink = { write() { return true; }, on() {}, once() {}, removeListener() {}, listenerCount() { return 0; } };
const quiet = new console.Console(sink, sink);
bench("console.Console: log a flat object", () => quiet.log(flat));
bench("console.Console: log a nested object", () => quiet.log(nested));
