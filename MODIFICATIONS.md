# N3 Hub changes from OpenN3Display

N3 Hub is based on OpenN3Display v0.6.3, upstream commit `9d6d3bab559fba1118f607877ee56fcafb686256`.
The upstream source and its notices are retained in this repository. See
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and [`LICENSE`](LICENSE).

N3 Hub changes in this source snapshot:

- Renamed the desktop product and first N3 Hub version to `0.1.0`.
- Added a SteamVR page that explicitly says tracking is not available yet.
- Pointed the updater and release package names at `KOSTAKISapoTaTemu/GogglesN3VR`.
- Disabled update-package verification until N3 Hub has its own release signing key.
- Separated N3 Hub settings and recordings from OpenN3Display's folders.
- Kept the upstream internal Python package and goggles component names for compatibility.

The app does not currently provide SteamVR tracking. This page is a product placeholder only.
