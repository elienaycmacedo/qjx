/** @jsxRuntime classic
 *  @jsx h */
const h = (t, p, ...c) => 1, onde = () => +new Error().stack.match(/linha\.jsx:(\d+)/g)[1].slice(10);
console.log(<div
  x="1"

  // comentario
  y={console.log(onde())}
>
  texto
  {/* a
      b */}
  <b z={`um
dois`} w={console.log(onde())}>{
    console.log(onde())
  }</b>
</div>, onde()); console.log(onde());
console.log(onde());
