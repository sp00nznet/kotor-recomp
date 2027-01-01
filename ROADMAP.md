# Roadmap

## Bring-up

In order; each is done when its check is in the conformance harness or the docs.

1. **Open the footlocker.** Trask's footlocker tutorial now answers in both the lifted run
   and `--original` (docs/testing.md); script selecting and opening the footlocker, and make
   it a harness milestone.
2. **The first fights as harness milestones.** They are played by `--remote` (docs/testing.md), not yet scored.
3. **The gamepad on a real controller.**
4. **Sound tests**, by ear: music, voices, effects and the movies.
5. **Move oracle.c into pcrecomp's native32**: civ3, Red Alert 2 and KotOR each carry
   a copy.

## Fixes (the reason for the project)

Each is a host hook. The list and the evidence for each is in [docs/RECON.md](docs/RECON.md).

- Lighting, fog, soft shadows and framebuffer effects on the
  `ARB_fragment_program` path, which today's drivers expose.
- Multi-core lockups (the reason players set the affinity to one core).

Done: the frame limit, the grass, widescreen and any resolution, movies in the window, controller support and
the black desktop ([docs/remaster.md](docs/remaster.md)).

## Deferred

- The Mac (Aspyr) and Xbox builds.
- KotOR II: a separate repo, the way each Westwood game is its own.

## Out of scope

- Content and script bugs: they live in the game data, and the KotOR 1
  Community Patch already fixes them.
- Distributing anything from the game: no exe, no lifted C, no assets.
