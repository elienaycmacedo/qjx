function pos(e) { return e.stack.split('\n').map(s => s.trim()).filter(s => /:\d+:\d+\)?$/.test(s)).slice(1, 2).map(x => /:(\d+:\d+)\)?$/.exec(x)[1]).join(' '); }
function t(n, f) { try { f(); } catch (e) { console.log(n, pos(e)) } }
const bad = () => { throw Error('x') }, o = { f: bad, a: [bad], g: () => bad };
t('name', () => { bad(); });
t('paren', () => { (bad)(); });
t('paren2', () => { (0, bad)(); });
t('fn', () => { (function () { throw Error('x') })(); });
t('fn args', () => { (function () { throw Error('x') })(1, 2); });
t('fn space', () => { (function () { throw Error('x') })  (); });
t('arrow', () => { (() => { throw Error('x') })(); });
t('fn inside', () => { (function () { throw Error('x') }()); });
t('plus', () => { +function () { throw Error('x') }(); });
t('elem', () => { o.a[0](); });
t('elem str', () => { o['f'](); });
t('double', () => { o.g()(); });
t('double arg', () => { o.g(1)(2); });
t('cond', () => { (1 ? bad : 0)(); });
t('iife var', () => { const x = (() => { throw Error('x') })(); });
t('opt', () => { bad?.(); });
t('opt member', () => { o?.f(); });
t('opt member2', () => { o.f?.(); });
t('spread', () => { bad(...[1]); });
t('spread paren', () => { (bad)(...[1]); });
t('lf', () => { (function () { throw Error('x') })
  (); });
