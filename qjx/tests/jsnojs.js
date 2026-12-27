/** @jsxRuntime automatic */
const A = p => p.a; console.log((<div a="1" />).type, 1 < 2, (<><A a={2}/></>).props.children.props.a);
