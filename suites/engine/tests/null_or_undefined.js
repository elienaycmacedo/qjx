import {assert} from "./assert.js"

let ex
try {
    null.x
} catch (e) {
    ex = e
}
assert(ex instanceof TypeError)
assert(ex.message, "null is not an object (evaluating 'null.x')")
ex = undefined

try {
    null["x"]
} catch (e) {
    ex = e
}
assert(ex instanceof TypeError)
assert(ex.message, "null is not an object (evaluating 'null.x')")
ex = undefined

try {
    undefined.x
} catch (e) {
    ex = e
}
assert(ex instanceof TypeError)
assert(ex.message, "undefined is not an object (evaluating '(void 0).x')")
ex = undefined

try {
    undefined["x"]
} catch (e) {
    ex = e
}
assert(ex instanceof TypeError)
assert(ex.message, "undefined is not an object (evaluating '(void 0).x')")
ex = undefined
