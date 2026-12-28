# vendor

Sources from other projects that the build uses but this repository does not keep.

`icu/` is ICU 79.1, which `qjx` needs for Intl. Unpack its sources here, so that
`vendor/icu/source` exists. From the root of the repository:

```sh
curl -LO https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
tar xzf icu4c-79.1-sources.tgz -C vendor
rm icu4c-79.1-sources.tgz
zig build -Dicu=vendor/icu/source
```

In PowerShell, call `curl.exe`, since `curl` there is another command:

```powershell
curl.exe -LO https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
tar -xzf icu4c-79.1-sources.tgz -C vendor
Remove-Item icu4c-79.1-sources.tgz
zig build -Dicu=vendor/icu/source
```

Git ignores `vendor/icu`.
