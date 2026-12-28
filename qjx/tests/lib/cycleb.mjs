import * as ns from "../cyclea.mjs"; console.log(ns); console.log({ ns }, [ns]); try { Object.keys(ns); } catch (e) { console.log(e.name); } globalThis.after = () => console.log(ns);
