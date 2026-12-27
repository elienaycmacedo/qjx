/* Array.fromAsync(). Compiled to bytecode in builtin-array-fromasync.h */
;(function(Array, TypeError, asyncIterator, defineProperty, iterator, call, isConstructor) {
    "use strict" // result.length=i should throw if .length is not writable
    return async function fromAsync(arrayLike, mapFn=undefined, thisArg=undefined) {
        if (mapFn !== undefined && typeof mapFn !== "function") throw new TypeError("not a function")
        let result, i = 0, kind = asyncIterator, method = arrayLike[asyncIterator]
        if (method == null) method = arrayLike[kind = iterator]
        if (method == null) {
            let {length} = arrayLike
            length = +length
            length = length > 0 ? length < 0x1fffffffffffff ? length - length % 1 : 0x1fffffffffffff : 0
            result = isConstructor(this) ? new this(length) : Array(length)
            while (i < length) {
                let value = await arrayLike[i]
                if (mapFn) value = await call(thisArg, mapFn, value, i)
                defineProperty(result, i++, {__proto__: null, value, writable: true, enumerable: true, configurable: true})
            }
        } else {
            const iter = call(arrayLike, method)
            if (iter === null || typeof iter !== "object" && typeof iter !== "function") throw new TypeError("not an object")
            result = isConstructor(this) ? new this() : Array()
            // for await closes the iterator, waiting for return(), only when it is left early
            for await (let value of {__proto__: null, [kind]: () => iter}) {
                if (mapFn) value = await call(thisArg, mapFn, value, i)
                defineProperty(result, i++, {__proto__: null, value, writable: true, enumerable: true, configurable: true})
            }
        }
        result.length = i
        return result
    }
})
