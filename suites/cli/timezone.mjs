import * as std from "qjs:std";
const f = () => [new Date(1719835200000).getHours(), new Date(1547000000000).getTimezoneOffset(), Intl.DateTimeFormat().resolvedOptions().timeZone, Temporal.Now.timeZoneId()].join(" ");
for (const z of ["Asia/Tokyo", "Bogus/Zone", "america/new_york", "GMT+3", "Europe/Paris"]) { std.setenv("TZ", z); console.log(z, f()); }
