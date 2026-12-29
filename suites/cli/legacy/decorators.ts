// The decorators of TypeScript before TC39's, with emitDecoratorMetadata and
// useDefineForClassFields: false, from tsconfig.json and the base.json it extends.
const seen: string[] = [];
(Reflect as any).metadata = (key: string, value: any) => (target: any, name?: any) => {
  seen.push(`${name === undefined ? "class" : String(name)} ${key} ${Array.isArray(value) ? value.map(v => v.name).join(",") : value === undefined ? "undefined" : value.name}`);
};
function tag(label: string) {
  return (target: any, name?: any, desc?: any) => { seen.push(`${label} ${name === undefined ? target.name : String(name)} ${desc ? "desc" : "none"}`); };
}
function param(label: string) {
  return (target: any, name: any, index: number) => { seen.push(`${label} ${String(name)} ${index}`); };
}
class Service {}
@tag("class")
class C {
  constructor(@param("ctor") public service: Service, count: number) {}
  @tag("method") run(@param("arg") a: string, ...rest: number[]): boolean { return C === Named; }
  @tag("field") value: string | null;
  @tag("static") static make(): C { return new C(new Service(), 1); }
}
const Named = C;
class Base { set x(v: number) { seen.push(`setter ${v}`); } }
class Derived extends Base { x = 1; y: number; }
const d = new Derived();
console.log(seen.join("\n"));
console.log(C.make().run("a"), Object.keys(d).join(","));
