---
name: analyze-size
description: Find out how much flash, RAM and stack an app or a change uses, which components, files and functions take the space, and why something is in the binary, with analyze.sh. Use for questions about binary size or memory, when an app no longer fits its partition, or to state what a change costs.
---

# Analyse size

`./analyze.sh <app> <command>` builds the app first and never touches the board. `./analyze.sh help` lists all commands.

## What does a change cost?

1. Before the change: `./analyze.sh <app> size-save before`
2. Make the change.
3. `./analyze.sh <app> size-diff before`

Compare the same app with the same configuration. A constant +64 bytes in `libesp_hw_support.a` comes from the way the tool counts; ignore it. Choose an app that uses the component, because the linker drops what nothing calls.

## Where does the space go?

1. `./analyze.sh <app> size`: totals for each memory region, and the room left in the 2 MB app partition.
2. `./analyze.sh <app> size-detail`: by component, then by source file.
3. `./analyze.sh <app> symbols 30 [PATTERN]`: the largest functions and variables, optionally only those whose name or file matches.
4. `./analyze.sh <app> strings [PATTERN]`: text constants, often a surprise in size.
5. `./analyze.sh <app> where SYMBOL`: address, size, section and source line. The section tells whether it is in flash, IRAM or RAM.
6. `./analyze.sh <app> components`: what is built at all. If a component should not be there, look at `PRIV_REQUIRES` and `REQUIRES`.

To see why an object was linked, search for it in `build/<project>.map`.

## Ways to make it smaller

- Find options with `./analyze.sh <app> config PATTERN`, change them in the app's `sdkconfig.defaults`, then run `./run.sh <app> clean`.
- Leave out features with Kconfig switches, as `components/nanopb/Kconfig` does.
- Compile one component for size, as `components/nghttp2/CMakeLists.txt` does with `-Os`.

## RAM and stack

- `size` shows static RAM only. Heap use has to be measured on the board: `diag_print()` gives free heap, the lowest value so far and the largest free block.
- `./analyze.sh <app> stack 25` lists the functions with the largest stack frames, each without the functions it calls. For a real task, take `stack_free` from `diag_print()` after it has done its hardest work.

## Reporting

Give the app, the figures before and after, and the difference in flash and static RAM. Mark heap figures as measured on a board or worked out. Put lasting results into `docs/measurements.md`.
