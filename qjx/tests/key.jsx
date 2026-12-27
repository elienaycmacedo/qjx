const p = { key: "s", a: 1 }, q = { a: 1 }, s = x => console.log(JSON.stringify(x));
s(<b {...p} />); s(<b {...p} key="k" />); s(<b {...q} key={1}>x</b>); s(<b {...q} key="k"><i /><u /></b>); s(<b key="z" {...p} />); s(<b key="z" {...q} />); s(p);
s(<b key />); s([<b x key a="1" />]);
{ const z = { z: 1 }, e = <b a={1} __proto__={z} />; console.log(Object.getPrototypeOf(e.props) === z, JSON.stringify(e.props)); }   // como no Bun e no React
