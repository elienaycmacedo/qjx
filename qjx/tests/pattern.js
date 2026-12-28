function pos(e) { const m = e.stack.split('\n').map(s => s.trim()).filter(s => /:\d+:\d+\)?$/.test(s)).slice(0, 2); return m.map(x => /:(\d+:\d+)\)?$/.exec(x)[1]).join(' '); }
function t(n, f) { try { f(); console.log(n, 'none') } catch (e) { console.log(n, pos(e)) } }
const none = null, id = x => x;
t('decl', () => { const { a } = null; });
t('decl var', () => { const { a } = none; });
t('decl call', () => { const { a } = id(null); });
t('decl after', () => { id(1); const { a } = null; });
t('decl multi', () => {
  const x = id(1);
  const {
    a,
    b
  } = null;
});
t('decl let2', () => {
  let q = 1;
  let { a } = undefined;
});
t('nested', () => { const { a: { b } } = { a: null }; });
t('nested var', () => { const o = { a: null }; const { a: { b } } = o; });
t('nested 2', () => { const o = { a: { b: null } }; const { a: { b: { c } } } = o; });
t('nested def', () => { const { a: { b } = null } = {}; });
t('assign', () => { let a; ({ a } = null); });
t('assign var', () => { let a; ({ a } = none); });
t('assign nested', () => { let b; ({ a: { b } } = { a: null }); });
t('param', () => { (function ({ a }) {})(null); });
t('param arrow', () => { (({ a }) => a)(null); });
t('param 2', () => { (function (x, { a }) {})(1, null); });
t('param def', () => { (function ({ a } = null) {})(); });
t('param def ok', () => { (function ({ a } = {}) {})(null); });
t('param nested', () => { (function ({ a: { b } }) {})({ a: null }); });
t('param named', () => {
  function f(x,
    { a }, y) { return a; }
  f(1);
});
t('param method', () => { ({ m({ a }) {} }).m(); });
t('param class', () => { new (class { constructor({ a }) {} })(); });
t('for of', () => { for (const { a } of [null]) ; });
t('for of 2', () => { for (const { a } of [1, null]) { id(1); } });
t('for', () => { for (const { a } = null; ;) ; });
t('array inside', () => { const [{ a }] = [null]; });
t('empty', () => { const {} = null; });
t('computed', () => { const { [id('a')]: b } = null; });
t('with default', () => { const { a = id(1), b } = null; });
t('two', () => { const { a } = { a: 1 }, { b } = null; });
