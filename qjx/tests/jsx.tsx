const C = (p: { a: number }) => <b>{p.a}</b>;
const e = <div id="x" key="k"><C a={1} />texto{2}</div>;
console.log(JSON.stringify(e.props.id), e.key, e.props.children.length, e.props.children[0].type(e.props.children[0].props).props.children, (<></>).type === Symbol.for("react.fragment"));
