/** @jsxRuntime classic
 *  @jsx h */
const h = (t, p, ...f) => `<${t}${p ? " " + Object.keys(p) : ""}>${f.join("")}</${t}>`;
console.log(<a href="1"><b>hi</b></a>);
