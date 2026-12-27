function f() { console.trace("msg", { a: 1 }, 2); console.trace("%s-%d", "a", 1); console.group("g"); console.trace("dentro"); console.groupEnd(); return 1; }
f(); console.trace("fim");
