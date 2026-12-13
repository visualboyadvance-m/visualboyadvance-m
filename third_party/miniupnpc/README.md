# miniupnpc 2.3.5 (vendored)

The UPnP IGD client library by Thomas Bernard, used by the network link
(`ENABLE_UPNP`, `src/core/gba/linkUpnp.cpp`) to forward the link port on
the router while this instance is a link server, and to read the router's
external address for the link dialog.

- Upstream: https://miniupnp.tuxfamily.org/ ,
  https://github.com/miniupnp/miniupnp
- Archive: https://github.com/miniupnp/miniupnp/releases/download/miniupnpc_2_3_5/miniupnpc-2.3.5.tar.gz
- SHA-256 of the archive:
  `b9a1e57233216c5f62572de6d628e73e910f50cdb71e9c0eb89b169ce154d256`
- License: BSD 3-Clause, see `LICENSE`.

Kept: the library sources in `src/` and its public headers in `include/`,
`miniupnpcstrings.h.cmake`, `LICENSE`, `README`, `VERSION` and
`Changelog.txt`, all unmodified. Dropped: upstream's CMakeLists.txt and
Makefiles, the `upnpc`/`listdevices` programs, the tests and their data, and
the Python, Java and MSVC project files. `CMakeLists.txt` here is ours and
builds the static library only.
