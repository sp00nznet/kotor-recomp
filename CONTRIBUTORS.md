# Contributors

Thank you to everyone who has contributed code, fixes, testing, or a hard-won
debugging insight. If you've contributed and aren't listed (or a line is
wrong), open a PR against this file.

## Maintainer

### Ned Heller ([@sp00nznet](https://github.com/sp00nznet))
Project creator and maintainer. The host, the bring-up, and the pcrecomp
toolkit it is built with.

## Contributors

### [@Firestorm808](https://github.com/Firestorm808)
Tracked the missing menu buttons down to one miscompiled sign test under MSVC
19.51, with a probe of all 256 inputs (#1); the fix went into pcrecomp for every
title. Then read the host and the toolkit runtime and reported the driver
answers that are not functions (#4), the exports used without a check (#5), the
allocations used without one (#6), and the mute that `--sound` left on (#7).
