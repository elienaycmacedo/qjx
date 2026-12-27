const f = (a: number)
: number => a;
const g = <T>(a: T)
    : T => a, h = async (a: number) // c
/* d */ : Promise<number> => a, y = true;
const k = y ? (f(5))
  : (b: number) => b;
const m = y ? (a: number)
  : string => "s" + a : null;
console.log(f(1), g("x"), await h(2), k, m!(3));
switch (1 as number) { case (1)
: console.log("caso"); }
