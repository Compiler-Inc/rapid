The fixtures of places and accessors.

  X.swift   the source
  X.tt      its typed tree: the stock compiler's dump, converted, then put into the form our tree builder writes.
            Bodies that wait for the check of moves or for late opening of existentials are left out.
  X.trace   per function the order of accesses, calls, writes and yields that our lowering makes. This is our output, not
            stock's: it was compared with stock's raw SIL when it was stored, and has to be compared again if it changes.

Differences from stock's raw SIL that are meant:
  - the [unsafe] accesses around the memory of an addressor are not written;
  - the block of a nil trap stands elsewhere, so its call is listed at another point;
  - the setter of a tuple assigns it whole, not element by element;
  - weak and unowned memory is written with store_ref, where stock has assign or store_weak;
  - the address of a global of another actor is taken and read after one hop; stock goes there twice;
  - accesses to a variable in a box say `dynamic` at once; stock leaves it open in raw SIL and decides the same later;
  - Array elements are changed with get and set, because the library of the tests declares no `_modify` for them.
Not made here: witnesses, vtable thunks, deinit, initializers of globals and derived members.
Known to be wrong: the getter of `unownedExecutor`, which every actor gets without writing it, calls itself here. Stock builds
the executor with buildDefaultActorExecutorRef. The lowering of actors has to make that getter; then its two lines go.
