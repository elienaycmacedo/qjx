/** @jsxRuntime classic
 *  @jsx h */
const h = (t, p, ...c) => 1, where = () => +new Error().stack.match(/line\.jsx:(\d+)/g)[1].slice(9);
console.log(<div
  x="1"

  // comment
  y={console.log(where())}
>
  text
  {/* a
      b */}
  <b z={`one
two`} w={console.log(where())}>{
    console.log(where())
  }</b>
</div>, where()); console.log(where());
console.log(where());
