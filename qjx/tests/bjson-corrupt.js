import * as bjson from "qjs:bjson";
// corrupt bjson data: it may throw, but never crash or read outside the buffer
const rab=new ArrayBuffer(8,{maxByteLength:16}),L=[new Uint8Array([1,2,3,4]),new Uint32Array(rab,4,1),new Float64Array(2),{a:new Int16Array(3),b:[1,"x",2n],d:new Date(1)},new Uint8Array(rab),new Map([[1,new Set([2])]])];
let s=1,ok=0,err=0;const r=n=>(s=(s*1103515245+12345)&0x7fffffff)%n;
for(const v of L){const w=new Uint8Array(bjson.write(v,bjson.WRITE_OBJ_REFERENCE??0));for(let i=0;i<1500;i++){const c=w.slice();for(let k=1+r(3);k--;)c[r(c.length)]=r(2)?r(256):[0,127,128,255][r(4)];const n=r(5)?c.length:r(c.length+1);try{const x=bjson.read(c.buffer,0,n);if(ArrayBuffer.isView(x)&&x.byteOffset+x.byteLength>x.buffer.byteLength)throw 1;ok++}catch(e){if(e===1){console.log("OUTSIDE");}err++}}}
console.log(ok > 0, err > 0);
for(const f of [()=>{const a=new ArrayBuffer(4),u=new Uint8Array(a);a.transfer();bjson.write(u)},()=>{const a=new ArrayBuffer(8,{maxByteLength:8}),u=new Uint8Array(a,4,4);a.resize(2);bjson.write({u})}])try{f();console.log("ACCEPTED")}catch(e){console.log(e.name)}
