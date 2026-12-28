print(new Intl.NumberFormat("pt-BR", { style: "currency", currency: "BRL" }).format(1234.5).replace(/\s/g, " "), new Date(0).toLocaleDateString("pt-BR", { timeZone: "UTC", month: "long" }));
print(Temporal.ZonedDateTime.from("2024-07-01T00:00[America/New_York]").offset, Temporal.PlainDate.from("2024-02-10[u-ca=hebrew]").monthCode, ["z", "ä", "a"].sort(new Intl.Collator("de").compare).join(""));
