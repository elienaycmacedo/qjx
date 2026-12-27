/** @jsxRuntime classic */ const h = 1;
function pos(f) { try { f(); } catch (e) { return e.name + " " + /:(\d+:\d+)\)?$/m.exec(e.stack.split("\n").find(l => /jsxpos/.test(l)))[1]; } }
globalThis.React = { createElement() { return 0; } };
console.log(pos(() => <A />), pos(() => <B
  c={1}><D.e /></B>), pos(() => <
    G.h x="1" />));
