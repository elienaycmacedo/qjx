import * as ns from "../lacoa.mjs"; console.log(ns); console.log({ ns }, [ns]); try { Object.keys(ns); } catch (e) { console.log(e.name); } globalThis.depois = () => console.log(ns);
