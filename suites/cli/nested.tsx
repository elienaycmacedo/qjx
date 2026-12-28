// JSX inside parentheses, brackets and braces: a lookahead must not read the text as code
type G = { f: <T>(a: T) => T };
const s = (x: any) => JSON.stringify(x, (k, v) => typeof v === "symbol" ? "F" : v && v.type ? [v.type, v.props.children ?? 0] : v), y = 2, o = { j: "oj" };
const g = ({ f }: G, a = <b>it's (</b>) => <i>{f(a)}</i>, h = <T,>(x: T) => x, k = <T extends object>(x: T) => x;
console.log(s([<b>a</b>, (<></>), <>]<o.j x={"}"} y=')' z=<u>`</u> />{`${y}}`}{/* ' */}</>]), s({ a: <b>{[<u>{"{"}</u>, y / 2 / 1]}</b> }));
console.log(s(g({ f: x => x })), s(h([<b>/</b>])), s(k({ y })), ((a = <b>)</b>, [c] = [<a:b />]) => s([a, c]))(), [y < 3, 3 > y].join());
let q; [q = <b>'</b>] = []; console.log(s(q), (await import("./lib/sum.ts")).sum(1, 1));
