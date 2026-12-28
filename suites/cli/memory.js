let a = []; try { for (;;) a.push({ i: 1 }); } catch (e) { console.log(e instanceof Error, e.name, e.message); } a = [];
for (let k = 0; k < 3; k++) { try { for (;;) a.push({ i: 1 }); } catch (e) { a = []; console.log(k, String(e)); } }
Promise.resolve().then(() => { for (;;) a.push({ i: 1 }); }).catch(e => { a = []; console.log("p", String(e)); });
