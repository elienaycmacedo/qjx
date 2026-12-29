# vendor

Sources from other projects that Tuxpo keeps in git, when it needs one that it does not fetch.

Today it keeps none. What the build and the test suites take from elsewhere is downloaded by the
build to `output/tmp/`, at the versions pinned in `build.zig`, and checked there: ICU 79.1 (by its
SHA-256), test262 and the TypeScript tests (by their commits).
