# Working agreement

Work autonomously on the requested feature or fix. Once it is tested and
functional, commit it and push directly to main without asking for another
confirmation. Keep unrelated local changes out of the commit.

GitHub Actions builds the ISO and publishes a prerelease after a push.
Do not deliver a local ISO; local builds are for validation.

## Where code goes

- `kernel/`: only the core that needs ring 0: scheduling, memory, cores,
  interrupts, time, system calls, /proc, ttys, packages, users.
- `drivers/`, `gpu/`, `fs/`, `net/`, `usb/`: hardware, graphics, file
  systems, the network stack and its cards, USB.
- `gui/`: the desktop; `web/`: the browser engine and its kernel glue.
- New programs and anything that can run in ring 3 go in `apps/` or
  `ports/`, not in the kernel (docs/RING3.md).

The kernel build puts every one of these folders on the include path.
docs/INTERNALS.md has the tree.
