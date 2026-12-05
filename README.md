# Generated apply code follows IND/IND_STATIC without the acquire fence

GHC's generated `stg_ap_*` functions inline the IND/IND_STATIC case of the apply dispatch and skip
step (E2) of `Note [Heap memory barriers]`. On AArch64 that lets a thread applying a CAF that
another capability is concurrently locking read the freshly published `IND_STATIC` header together
with the indirectee's pre-publication zero, and enter address 0.

Affects `master` and 9.14.1. We hit it as a `SIGSEGV` about once a day in CI on aarch64-darwin.

## Running it

On any AArch64 machine (the test uses AArch64 inline assembly), with a C compiler:

```
make check
```

It runs the load pair five times as GHC generates it today and five times with the fence added,
printing how many reads saw the published header with a zero indirectee.

## The rule

`rts/include/stg/SMP.h`, `Note [Heap memory barriers]`, on entering an indirection:

> E1. jump into the entry code of the indirection […] this of course implies that we have already
> read the thunk's info table pointer, which is done with a relaxed load.
> **E2. acquire-fence**
> E3. acquire-load the indirectee. […]
>
> The release/acquire pair (U2)/(E2) is somewhat surprising but is necessary as the C11 memory model
> does not guarantee that the store (U1) is visible to (E3) despite (U1) preceding (U2) in
> program-order (due to the relaxed ordering of (E3)).

`rts/StgMiscClosures.cmm` obeys it — `stg_IND`, `stg_IND_STATIC` and `stg_BLACKHOLE` each emit
`ACQUIRE_FENCE_ON(node + OFFSET_StgHeader_info)` before the `%acquire`.

## Where it is missing

The apply code does not enter that code; it inlines the follow, and omits E2.

- `utils/genapply/Main.hs`, `case IND, IND_STATIC:` — emits only
  `p = %acquire StgInd_indirectee(R1);` after a relaxed `info = %INFO_PTR(R1)`. This is the one that
  matters for an ordinary build: it lands in every `stg_ap_*` in `AutoApply.cmm`.
- `rts/Apply.cmm`, the `again:` loop in `stg_ap_0_fast` — same, under a comment stating that it
  obeys the note. That loop is inside the `#else` of `#if !defined(PROFILING)`, so it reaches only
  profiled builds.

`ldar` orders accesses that follow it. It does not order the earlier relaxed load of the info
pointer before it.

In a stock `libHSrts-1.0.3_thr.a` for aarch64-darwin, `AutoApply.thr_o` has 14 `ldar` and 0 `dmb`,
while `StgMiscClosures.thr_o` has 5 `ldar` and 4 `dmb`.

## Why it faults

For a static CAF the pre-publication value of `indirectee` is the data segment's zero.
`rts/sm/Storage.c:lockCAF` claims the CAF with a CAS to `stg_WHITEHOLE_info`, then
`RELEASE_STORE(&caf->indirectee, bh)` and `SET_INFO_RELEASE(caf, &stg_IND_STATIC_info)` — a correct
write side. A reader whose two loads are reordered gets `R1 = 0` and dereferences it.

Our crashes are all the same instruction, ~60 ms after launch, which is when CAFs are first
evaluated (GHC 9.14.1, aarch64-darwin, Apple M4, `-threaded -N10`, twelve processes starting at
once):

```
     and  x17, x22, #0x7          ; GETTAG(R1)
     mov  x15, #0x2
     cmp  x17, x15
     b.eq <arity-2 fast path>
     and  x22, x22, #~7           ; R1 = UNTAG(R1)
 --> ldr  x17, [x22]              ; info = %INFO_PTR(R1)   <-- SIGSEGV, x22 == 0
     ldur w15, [x17, #-0x8]
```

The register state shows this is the second time around the dispatch loop — `x14` holds the
closure-type jump table base, and `x15 == 2`, `x17 == 0` are what the first three instructions
produce from `x22 == 0`. The jump table sends types 27/28 to the unfenced follow:

```
     add  x17, x22, #0x8
     ldar x17, [x17]
     mov  x22, x17
     b    <again:>
```

## Reproducing the reordering

`litmus.c` isolates the load pair. Each slot is a fresh, write-once, `StgIndStatic`-shaped object;
the writer publishes it the way `lockCAF` does, and the reader performs the loads the generated
apply code performs, recording the first read in which the header says published. `BAD` counts
readers that saw the published header with a zero indirectee — the state that faults.

On an M4 under macOS 26.3.1:

```
== as GHC generates today (no acquire fence) ==
BAD(info=NEW,indirectee=0)=17
BAD(info=NEW,indirectee=0)=21
BAD(info=NEW,indirectee=0)=7
BAD(info=NEW,indirectee=0)=12
BAD(info=NEW,indirectee=0)=2
== with the acquire fence (dmb ishld) ==
BAD(info=NEW,indirectee=0)=0   (x5)
```

59 violations in 10^9 samples without the fence, none with it.

## Fix

`fix.patch` adds the E2 fence at both sites. With it applied, `AutoApply.thr_o` goes from 0 `dmb` to
14 (one per `ldar`), `Apply.thr_p_o` from 0 to 1, and the apply path in a linked executable becomes:

```
  dmb  ishld
  add  x17, x22, #0x8
  ldar x17, [x17]
```

## Possibly the same defect, not investigated

`rts/Compact.cmm:101` follows `IND`/`IND_STATIC` with the same relaxed-info-load-then-acquire-load
shape and no fence. The four MVar sites in `rts/PrimOps.cmm` are fine — they use `GET_INFO_ACQUIRE`,
which orders the indirectee load without a separate fence.
