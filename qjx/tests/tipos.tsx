const List = (p: any) => p, A = { B: List };
const h = [
  <List<{ id: number }> />, <List<() => void> items={[1]} />, <List<(x: number) => { a: string }>>t</List>,
  <A.B<Map<string, () => void>, { a: ">"; b: `}` }> x="1">{2}</A.B>, <List<Array<{ a: number }>>/>, <List<typeof List extends (x: infer U) => any ? U : never>></List>,
  <List<
    { a: 1 /* > */; // }
      b?: 2 }
  > y="2" />, (<List<{ c: 3 }> z>{1 > 0 ? "s" : "n"}</List>),
];
const f = <T,>(a: T) => (<List<{ v: T }> v={a} />);
console.log(JSON.stringify([...h, f(7)].map((e: any) => e.props)));
try { (() => { throw new Error("linha"); })(); } catch (e: any) { console.log(/:(\d+):\d+\)?\n/.exec(e.stack)![1]); }
