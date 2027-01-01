/-
  RapidProofs/StackFrameSoundness.lean

  Formal proofs of synchronous arm64 stack-frame addressing invariants matching
  `one/em_frame.c`, `one/em_a64.c`, `one/em_field.c`, `one/em_builtin.c`,
  `one/em_prologue.c`, `one/em_call.c`, and `one/em_regcache.c`:
    1. SP-relative sync frame slot addressing invariant (`em_slot` / `canon_slot`):
       `sp_off = from_fp + sp_delta` resolves to the exact same effective address
       as `x29 + from_fp` whenever `!frameless && !dynamic_sp && frame_bytes > 0`
       and `sp_off >= 0`, and canonicalizes uniquely back to `from_fp`.
    2. Raw `[sp, #-16]!` / `[sp], #16` push/pop `sp_delta` preservation:
       - Tracked push/pop (`in_struct`: `sp_delta += 16 / -= 16`) preserves
         `fp = sp + sp_delta` and every slot's effective address.
       - `WILL_THROW` load-before-push preserves the true slot address and
         restores caller `x21` and `sp`.
       - Formal counterexample: raw push *before* SP-relative load (without
         updating `sp_delta`) shifts the effective read address by `-16` bytes.
    3. Fast-tail frame equivalence (`try_fast_tail` / `emit_fast_tail`):
       - A frameless tail-forwarding thunk preserves caller `sp`, `fp`, and `lr`
         identically to a full prologue/epilogue + tail branch, using 0 stack bytes.
       - Phase 1 move / Phase 2 load disjointness guards (`em_frame.c:817-820`)
         preserve all read, kept, and indirect-target registers.
-/

import RapidProofs.Arm64ABI

namespace RapidProofs.StackFrameSoundness

open RapidProofs.Arm64ABI

/-! ## 1. SP-Relative Sync Frame Slot Addressing (`em_slot` / `canon_slot`) -/

inductive FrameMode where
  | sync
  | async
  | coro
  deriving DecidableEq, Repr

/-- Memory operand `[base, #offset]` matching C `EmMem`. -/
structure MemLoc where
  base : Reg
  offset : Int
  deriving DecidableEq, Repr

/-- Frame layout plan fields relevant to `em_slot` (`one/em_frame.c:17-30`). -/
structure SyncPlan where
  mode : FrameMode
  base : Reg
  origin : Int
  frameless : Bool
  dynamicSp : Bool
  frameBytes : Nat
  saveBytes : Nat
  deriving DecidableEq, Repr

/-- Dynamic stack/frame register state inside an `EM_SYNC` function body.
    Addresses are modeled over `Int` so subtraction never silently saturates. -/
structure FrameState where
  sp : Int
  fp : Int
  spDelta : Int
  deriving DecidableEq, Repr

/-- Fundamental frame invariant maintained by `em_frame_open` + `em_adjust_sp`
    + tracked pushes/pops: `sp = fp - spDelta`, equivalently `fp = sp + spDelta`. -/
def FrameInv (st : FrameState) : Prop :=
  st.fp = st.sp + st.spDelta

/-- Effective machine address denoted by `[m.base, #m.offset]`. -/
def evalAddr (st : FrameState) (m : MemLoc) : Int :=
  if m.base == rSP then st.sp + m.offset
  else if m.base == rFP then st.fp + m.offset
  else m.offset

/-- Signed offset below `x29` (`from_fp = -save_bytes - offset`). -/
def fromFp (plan : SyncPlan) (offset : Nat) : Int :=
  -(plan.saveBytes : Int) - (offset : Int)

/-- Predicate matching the SP-relative branch condition in `one/em_frame.c:23-26`. -/
def useSpRelative (plan : SyncPlan) (st : FrameState) (offset : Nat) : Bool :=
  plan.mode == .sync &&
  !plan.frameless &&
  !plan.dynamicSp &&
  (0 < plan.frameBytes) &&
  (0 ≤ fromFp plan offset + st.spDelta)

/-- Exact mirror of `em_slot` for `EM_SYNC` non-SP-base frames (`one/em_frame.c:23-30`). -/
def emSlotSync (plan : SyncPlan) (st : FrameState) (offset : Nat) : MemLoc :=
  if useSpRelative plan st offset then
    { base := rSP, offset := fromFp plan offset + st.spDelta }
  else
    { base := rFP, offset := fromFp plan offset }

/-- Exact mirror of `canon_slot` (`one/em_regcache.c:209-219`) for `x29` / `sp` addresses. -/
def canonSlot (plan : SyncPlan) (st : FrameState) (m : MemLoc) : Option Int :=
  if m.base == rFP then
    some m.offset
  else if m.base == rSP && plan.mode == .sync && !plan.dynamicSp &&
          (0 < plan.frameBytes) && (0 < st.spDelta) then
    some (m.offset - st.spDelta)
  else
    none

theorem emSlotSync_sp_formula (plan : SyncPlan) (st : FrameState) (offset : Nat)
    (hmode : plan.mode = .sync)
    (hfl : plan.frameless = false)
    (hdyn : plan.dynamicSp = false)
    (hfb : 0 < plan.frameBytes)
    (hnn : 0 ≤ fromFp plan offset + st.spDelta) :
    emSlotSync plan st offset =
      { base := rSP, offset := fromFp plan offset + st.spDelta } := by
  have hcond : useSpRelative plan st offset = true := by
    simp [useSpRelative, hmode, hfl, hdyn, hfb, hnn]
  simp [emSlotSync, hcond]

theorem emSlotSync_sp_offset_nonneg (plan : SyncPlan) (st : FrameState) (offset : Nat)
    (hsp : (emSlotSync plan st offset).base = rSP) :
    0 ≤ (emSlotSync plan st offset).offset := by
  unfold emSlotSync at hsp ⊢
  cases hcond : useSpRelative plan st offset with
  | true =>
    simp only [hcond, ↓reduceIte]
    simp only [useSpRelative, Bool.and_eq_true, decide_eq_true_eq] at hcond
    exact hcond.2
  | false =>
    simp only [hcond, Bool.false_eq_true, ↓reduceIte] at hsp
    have hne : rFP ≠ rSP := by decide
    exact absurd hsp hne

/-- Core SP-relative addressing soundness: under `fp = sp + spDelta`,
    `emSlotSync` ALWAYS evaluates to the exact same machine address as `[x29, #from_fp]`,
    whether it selects SP-relative addressing or falls back to FP-relative. -/
theorem sync_sp_slot_addr_eq_fp (plan : SyncPlan) (st : FrameState) (offset : Nat)
    (hinv : FrameInv st) :
    evalAddr st (emSlotSync plan st offset) =
      evalAddr st { base := rFP, offset := fromFp plan offset } := by
  unfold emSlotSync evalAddr FrameInv at *
  have hne : (rFP == rSP) = false := by decide
  cases hcond : useSpRelative plan st offset with
  | true =>
    simp only [hcond, ↓reduceIte, beq_self_eq_true, hne, Bool.false_eq_true]
    omega
  | false =>
    simp only [hcond, Bool.false_eq_true, ↓reduceIte]

/-- Canonicalization round-trip (`em_regcache.c:209-219`): whenever `spDelta > 0`,
    `canonSlot` maps `emSlotSync` uniquely back to `fromFp`. -/
theorem canon_slot_roundtrip (plan : SyncPlan) (st : FrameState) (offset : Nat)
    (hdelta : 0 < st.spDelta) :
    canonSlot plan st (emSlotSync plan st offset) = some (fromFp plan offset) := by
  unfold emSlotSync canonSlot
  cases hcond : useSpRelative plan st offset with
  | true =>
    have hcond' := hcond
    simp only [useSpRelative, Bool.and_eq_true, beq_iff_eq, Bool.not_eq_true',
      decide_eq_true_eq] at hcond'
    have hmode : plan.mode = .sync := hcond'.1.1.1.1
    have hdyn : plan.dynamicSp = false := hcond'.1.1.2
    have hfb : 0 < plan.frameBytes := hcond'.1.2
    have hne : (rSP == rFP) = false := by decide
    simp only [hcond, ↓reduceIte, hne, Bool.false_eq_true, beq_self_eq_true,
      hmode, hdyn, hfb, hdelta, Bool.true_and, Bool.not_false, decide_eq_true_eq,
      and_self]
    simp [show fromFp plan offset + st.spDelta - st.spDelta = fromFp plan offset by omega]
  | false =>
    simp only [hcond, Bool.false_eq_true, ↓reduceIte, beq_self_eq_true]

/-- Direct `em_adjust_sp` (`one/em_a64.c:49-61`) state update. -/
def adjustSp (st : FrameState) (size : Nat) (allocate : Bool) : FrameState :=
  if allocate then
    { sp := st.sp - (size : Int), fp := st.fp, spDelta := st.spDelta + (size : Int) }
  else
    { sp := st.sp + (size : Int), fp := st.fp, spDelta := st.spDelta - (size : Int) }

theorem adjustSp_preserves_inv (st : FrameState) (size : Nat) (allocate : Bool)
    (hinv : FrameInv st) :
    FrameInv (adjustSp st size allocate) := by
  unfold adjustSp FrameInv at *
  cases allocate <;> simp <;> omega

theorem adjustSp_alloc_free_restores (st : FrameState) (size : Nat) :
    adjustSp (adjustSp st size true) size false = st := by
  cases st
  simp only [adjustSp, ↓reduceIte, Bool.false_eq_true]
  congr 1 <;> omega

theorem adjustSp_preserves_slot_addr (plan : SyncPlan) (st : FrameState)
    (size offset : Nat) (allocate : Bool) (hinv : FrameInv st) :
    evalAddr (adjustSp st size allocate) (emSlotSync plan (adjustSp st size allocate) offset) =
      evalAddr st (emSlotSync plan st offset) := by
  rw [sync_sp_slot_addr_eq_fp plan _ offset (adjustSp_preserves_inv st size allocate hinv),
      sync_sp_slot_addr_eq_fp plan st offset hinv]
  unfold evalAddr adjustSp
  have hne : (rFP == rSP) = false := by decide
  cases allocate <;> simp [hne]

/-! ## 2. Raw `[sp, #-16]!` / `[sp], #16` Push/Pop & `sp_delta` Preservation -/

/-- Extended state tracking `sp`, `fp`, `spDelta`, the saved-register value `x21`
    (or `base_reg` in `in_struct`), and a byte/word stack map `mem : Int → Nat`. -/
structure StackMachine where
  frame : FrameState
  mem : Int → Nat
  x21 : Nat

/-- Tracked push (`str xR, [sp, #-16]!` WITH `sp_delta += 16`, matching `in_struct`
    at `one/em_field.c:104-106`). -/
def trackedPush16 (m : StackMachine) (val : Nat) : StackMachine :=
  let newSp := m.frame.sp - 16
  { frame := { sp := newSp, fp := m.frame.fp, spDelta := m.frame.spDelta + 16 }
    mem := fun a => if a == newSp then val else m.mem a
    x21 := m.x21 }

/-- Tracked pop (`ldr x17, [sp], #16` WITH `sp_delta -= 16`, matching `in_struct`
    at `one/em_field.c:113-114`). -/
def trackedPop16 (m : StackMachine) : StackMachine × Nat :=
  let val := m.mem m.frame.sp
  let m' : StackMachine :=
    { frame := { sp := m.frame.sp + 16, fp := m.frame.fp, spDelta := m.frame.spDelta - 16 }
      mem := m.mem
      x21 := m.x21 }
  (m', val)

/-- Raw push (`str xR, [sp, #-16]!` WITHOUT updating `sp_delta`, as in
    `one/em_builtin.c:214`). -/
def rawPush16 (m : StackMachine) (val : Nat) : StackMachine :=
  let newSp := m.frame.sp - 16
  { frame := { sp := newSp, fp := m.frame.fp, spDelta := m.frame.spDelta }
    mem := fun a => if a == newSp then val else m.mem a
    x21 := m.x21 }

/-- Raw pop (`ldr xR, [sp], #16` WITHOUT updating `sp_delta`, as in
    `one/em_builtin.c:217`). -/
def rawPop16 (m : StackMachine) : StackMachine × Nat :=
  let val := m.mem m.frame.sp
  let m' : StackMachine :=
    { frame := { sp := m.frame.sp + 16, fp := m.frame.fp, spDelta := m.frame.spDelta }
      mem := m.mem
      x21 := m.x21 }
  (m', val)

theorem trackedPush16_preserves_inv (m : StackMachine) (val : Nat)
    (hinv : FrameInv m.frame) :
    FrameInv (trackedPush16 m val).frame := by
  unfold trackedPush16 FrameInv at *
  dsimp only
  omega

theorem trackedPop16_preserves_inv (m : StackMachine)
    (hinv : FrameInv m.frame) :
    FrameInv (trackedPop16 m).1.frame := by
  unfold trackedPop16 FrameInv at *
  dsimp only
  omega

/-- Tracked push preserves every `emSlotSync` effective address (`in_struct`). -/
theorem trackedPush16_preserves_slot_addr (plan : SyncPlan) (m : StackMachine)
    (val offset : Nat) (hinv : FrameInv m.frame) :
    evalAddr (trackedPush16 m val).frame (emSlotSync plan (trackedPush16 m val).frame offset) =
      evalAddr m.frame (emSlotSync plan m.frame offset) := by
  rw [sync_sp_slot_addr_eq_fp plan _ offset (trackedPush16_preserves_inv m val hinv),
      sync_sp_slot_addr_eq_fp plan m.frame offset hinv]
  unfold evalAddr trackedPush16
  have hne : (rFP == rSP) = false := by decide
  simp [hne]

/-- `in_struct` full push / arbitrary call / pop sequence (`one/em_field.c:104-115`):
    restores `sp`, `fp`, `spDelta`, preserves `FrameInv`, and returns the exact
    pushed `base_reg` value into `x17`. -/
theorem in_struct_push_pop_sound (m : StackMachine) (baseVal : Nat)
    (hinv : FrameInv m.frame)
    (call : StackMachine → StackMachine)
    (hcallFrame : ∀ s, (call s).frame = s.frame)
    (hcallTop : ∀ s, (call s).mem s.frame.sp = s.mem s.frame.sp) :
    let m1 := trackedPush16 m baseVal
    let m2 := call m1
    let (m3, popped) := trackedPop16 m2
    m3.frame = m.frame ∧ FrameInv m3.frame ∧ popped = baseVal := by
  dsimp only
  have hf2 : (call (trackedPush16 m baseVal)).frame = (trackedPush16 m baseVal).frame :=
    hcallFrame _
  have htop : (call (trackedPush16 m baseVal)).mem (call (trackedPush16 m baseVal)).frame.sp =
      baseVal := by
    rw [hf2, hcallTop]
    unfold trackedPush16
    simp
  refine ⟨?_, ?_, htop⟩
  · unfold trackedPop16
    rw [hf2]
    unfold trackedPush16
    cases hfr : m.frame
    dsimp only
    congr 1 <;> omega
  · have hfr : (trackedPop16 (call (trackedPush16 m baseVal))).1.frame = m.frame := by
      unfold trackedPop16
      rw [hf2]
      unfold trackedPush16
      cases m.frame
      dsimp only
      congr 1 <;> omega
    rw [hfr]
    exact hinv

/-- Balanced sequence of tracked push/pop pairs (modeled as a list of pushed values
    paired with LIFO pops) always preserves `FrameInv` and restores exact `(sp, fp, spDelta)`. -/
def runTrackedBalanced (m : StackMachine) : List Nat → StackMachine
  | [] => m
  | v :: vs => (trackedPop16 (runTrackedBalanced (trackedPush16 m v) vs)).1

theorem runTrackedBalanced_preserves_frame (m : StackMachine) (vals : List Nat) :
    (runTrackedBalanced m vals).frame = m.frame := by
  induction vals generalizing m with
  | nil => rfl
  | cons v vs ih =>
    simp only [runTrackedBalanced]
    unfold trackedPop16
    rw [ih (trackedPush16 m v)]
    unfold trackedPush16
    cases m.frame
    dsimp only
    congr 1 <;> omega

theorem runTrackedBalanced_preserves_inv (m : StackMachine) (vals : List Nat)
    (hinv : FrameInv m.frame) :
    FrameInv (runTrackedBalanced m vals).frame := by
  rw [runTrackedBalanced_preserves_frame]
  exact hinv

/-- Fixed `WILL_THROW` load-before-push sequence:
    1. Load error operand from `emSlotSync` using current valid `FrameState`.
    2. Raw-push caller's `x21` to `[sp, #-16]!`.
    3. Load error pointer into `x21` and call `swift_willThrow`.
    4. Raw-pop caller's `x21` from `[sp], #16`.
    Proves: the read address equals the true `[x29, #from_fp]` slot address,
    `sp`/`fp`/`spDelta` are restored, and caller `x21` is preserved. -/
theorem will_throw_load_before_push_sound (plan : SyncPlan) (m : StackMachine)
    (offset : Nat) (hinv : FrameInv m.frame)
    (rtCall : StackMachine → StackMachine)
    (hrtFrame : ∀ s, (rtCall s).frame = s.frame)
    (hrtTop : ∀ s, (rtCall s).mem s.frame.sp = s.mem s.frame.sp) :
    let loadAddr := evalAddr m.frame (emSlotSync plan m.frame offset)
    let m1 := rawPush16 m m.x21
    let m2 := { m1 with x21 := m.mem loadAddr }
    let m3 := rtCall m2
    let (m4, savedX21) := rawPop16 m3
    loadAddr = evalAddr m.frame { base := rFP, offset := fromFp plan offset } ∧
    m4.frame = m.frame ∧
    FrameInv m4.frame ∧
    savedX21 = m.x21 := by
  dsimp only
  have haddr : evalAddr m.frame (emSlotSync plan m.frame offset) =
      evalAddr m.frame { base := rFP, offset := fromFp plan offset } :=
    sync_sp_slot_addr_eq_fp plan m.frame offset hinv
  let m2 : StackMachine :=
    { rawPush16 m m.x21 with x21 := m.mem (evalAddr m.frame (emSlotSync plan m.frame offset)) }
  have hf3 : (rtCall m2).frame = (rawPush16 m m.x21).frame := hrtFrame m2
  have htop : (rtCall m2).mem (rtCall m2).frame.sp = m.x21 := by
    rw [hf3]
    have h := hrtTop m2
    rw [h]
    unfold m2 rawPush16
    simp
  have hfr : (rawPop16 (rtCall m2)).1.frame = m.frame := by
    unfold rawPop16
    rw [hf3]
    unfold rawPush16
    cases m.frame
    dsimp only
    congr 1 <;> omega
  refine ⟨haddr, hfr, ?_, htop⟩
  rw [hfr]
  exact hinv

/-- Drift counterexample (`one/em_builtin.c:213-220`):
    if `rawPush16` executes *before* `emSlotSync` without updating `spDelta`,
    an SP-relative slot read is silently shifted down by 16 bytes! -/
theorem will_throw_push_before_load_bug (plan : SyncPlan) (m : StackMachine)
    (offset : Nat) (hinv : FrameInv m.frame)
    (hmode : plan.mode = .sync)
    (hfl : plan.frameless = false)
    (hdyn : plan.dynamicSp = false)
    (hfb : 0 < plan.frameBytes)
    (hnn : 0 ≤ fromFp plan offset + m.frame.spDelta) :
    let m1 := rawPush16 m m.x21
    evalAddr m1.frame (emSlotSync plan m1.frame offset) =
      evalAddr m.frame { base := rFP, offset := fromFp plan offset } - 16 := by
  dsimp only
  have hdelta : (rawPush16 m m.x21).frame.spDelta = m.frame.spDelta := rfl
  have hslot : emSlotSync plan (rawPush16 m m.x21).frame offset =
      { base := rSP, offset := fromFp plan offset + m.frame.spDelta } := by
    rw [emSlotSync_sp_formula plan _ offset hmode hfl hdyn hfb (by rw [hdelta]; exact hnn), hdelta]
  rw [hslot]
  unfold evalAddr rawPush16 FrameInv at *
  have hne : (rFP == rSP) = false := by decide
  simp only [beq_self_eq_true, ↓reduceIte, hne, Bool.false_eq_true]
  omega

/-- Tracked push-before-load completely eliminates the `-16` shift bug. -/
theorem tracked_push_before_load_fixes_bug (plan : SyncPlan) (m : StackMachine)
    (offset : Nat) (hinv : FrameInv m.frame) :
    let m1 := trackedPush16 m m.x21
    evalAddr m1.frame (emSlotSync plan m1.frame offset) =
      evalAddr m.frame { base := rFP, offset := fromFp plan offset } :=
  sync_sp_slot_addr_eq_fp plan (trackedPush16 m m.x21).frame offset
    (trackedPush16_preserves_inv m m.x21 hinv)

/-! ## 3. Fast-Tail Frame Equivalence (`try_fast_tail` / `emit_fast_tail`) -/

/-- Caller entry context observed at the entry of a thunk and expected at the
    entry of its tail callee (`b callee` / `br x9`). -/
structure CallEntry where
  sp : Nat
  fp : Nat
  lr : Nat
  regs : RegFile

/-- Execute a Phase 1 list of register moves `(dst, src)` sequentially, mirroring
    `emit_fast_tail` (`one/em_call.c:157-186`). -/
def applyMoves (rf : RegFile) : List (Reg × Reg) → RegFile
  | [] => rf
  | (dst, src) :: rest => writePhys (applyMoves rf rest) dst (rf src)

/-- Execute a Phase 2 list of register updates `(dst, val)` (fused `project_box`
    adds or fixed scalar/pair loads) sequentially (`one/em_call.c:188-219`). -/
def applyLoads (rf : RegFile) : List (Reg × Nat) → RegFile
  | [] => rf
  | (dst, val) :: rest => writePhys (applyLoads rf rest) dst val

/-- Fast-tail thunk execution (`frameless = true`, `frame_bytes = 0`, `save_bytes = 0`):
    zero stack traffic, Phase 1 moves, Phase 2 loads, then `b callee` / `br x9`. -/
def fastTailEntry (c : CallEntry) (moves : List (Reg × Reg))
    (loads : List (Reg × Nat)) : CallEntry :=
  let rf1 := applyMoves c.regs moves
  let rf2 := applyLoads rf1 loads
  { sp := c.sp, fp := c.fp, lr := c.lr, regs := rf2 }

/-- Normal synchronous tail-call thunk: opens FP/LR + aligned frame, runs body,
    restores FP/LR and `sp`, then jumps to `callee` (`b callee`). -/
def normalTailEntry (c : CallEntry) (rawFrameBytes : Nat)
    (calleeRegs : RegFile) : CallEntry :=
  let spOpen := allocFrame (pushPair c.sp) rawFrameBytes
  let spAfterFree := freeFrame spOpen rawFrameBytes
  let spClose := popPair spAfterFree
  { sp := spClose, fp := c.fp, lr := c.lr, regs := calleeRegs }

/-- Fast-tail thunks preserve caller `sp`, `fp`, and `lr` identically. -/
theorem fast_tail_preserves_sp_fp_lr (c : CallEntry)
    (moves : List (Reg × Reg)) (loads : List (Reg × Nat)) :
    let out := fastTailEntry c moves loads
    out.sp = c.sp ∧ out.fp = c.fp ∧ out.lr = c.lr :=
  ⟨rfl, rfl, rfl⟩

/-- Fast-tail frame equivalence: at entry to the tail callee, `fastTailEntry`
    delivers the exact same `(sp, fp, lr)` as a full prologue + aligned frame +
    epilogue + tail branch (`normalTailEntry`), with 0 stack bytes allocated. -/
theorem fast_tail_equiv_normal_entry (c : CallEntry) (rawFrameBytes : Nat)
    (moves : List (Reg × Reg)) (loads : List (Reg × Nat))
    (hsp : 16 + alignStackFrame rawFrameBytes ≤ c.sp) :
    let ft := fastTailEntry c moves loads
    let nt := normalTailEntry c rawFrameBytes ft.regs
    ft = nt := by
  dsimp only [fastTailEntry, normalTailEntry]
  have hrestore : popPair (freeFrame (allocFrame (pushPair c.sp) rawFrameBytes) rawFrameBytes) =
      c.sp := by
    rw [alloc_free_restores_sp (by unfold pushPair; omega)]
    exact push_pop_pair_restores_sp (by omega)
  rw [hrestore]

/-- Any register not in the destination list of `applyMoves` is preserved. -/
theorem applyMoves_preserves_disjoint (rf : RegFile) (moves : List (Reg × Reg))
    (r : Reg) (hnot : ∀ p ∈ moves, r ≠ p.1) :
    applyMoves rf moves r = rf r := by
  induction moves with
  | nil => rfl
  | cons hd tl ih =>
    rcases hd with ⟨dst, src⟩
    simp only [applyMoves, writePhys]
    have hne : r ≠ dst := hnot (dst, src) (List.Mem.head tl)
    simp only [beq_false_of_ne hne, Bool.false_eq_true, ↓reduceIte]
    exact ih (fun p hp => hnot p (List.Mem.tail _ hp))

/-- Any register not in the destination list of `applyLoads` is preserved. -/
theorem applyLoads_preserves_disjoint (rf : RegFile) (loads : List (Reg × Nat))
    (r : Reg) (hnot : ∀ p ∈ loads, r ≠ p.1) :
    applyLoads rf loads r = rf r := by
  induction loads with
  | nil => rfl
  | cons hd tl ih =>
    rcases hd with ⟨dst, val⟩
    simp only [applyLoads, writePhys]
    have hne : r ≠ dst := hnot (dst, val) (List.Mem.head tl)
    simp only [beq_false_of_ne hne, Bool.false_eq_true, ↓reduceIte]
    exact ih (fun p hp => hnot p (List.Mem.tail _ hp))

/-- Fast-tail preserves every register disjoint from Phase 1 and Phase 2 writes
    (in particular all untouched callee-saved registers and `x20`, which
    `try_fast_tail` explicitly forbids writing at `one/em_frame.c:764,801`). -/
theorem fast_tail_preserves_untouched_reg (c : CallEntry)
    (moves : List (Reg × Reg)) (loads : List (Reg × Nat)) (r : Reg)
    (hm : ∀ p ∈ moves, r ≠ p.1) (hl : ∀ p ∈ loads, r ≠ p.1) :
    (fastTailEntry c moves loads).regs r = c.regs r := by
  dsimp only [fastTailEntry]
  rw [applyLoads_preserves_disjoint _ loads r hl,
      applyMoves_preserves_disjoint _ moves r hm]

/-- Phase 1 / Phase 2 non-clobber soundness matching the bitmask guard in
    `one/em_frame.c:817-820`:
    - `move_written` disjoint from `move_read ∪ keep_reg ∪ load_read`
    - `load_written` disjoint from `load_read ∪ keep_reg ∪ target_read`
    guarantees every kept register keeps its entry value AND every Phase 2 load
    base register retains its entry value when Phase 2 runs. -/
theorem fast_tail_phase_disjoint_sound (c : CallEntry)
    (moves : List (Reg × Reg)) (loads : List (Reg × Nat))
    (keepReg loadRead : Reg → Bool)
    (hMoveKeep : ∀ p ∈ moves, keepReg p.1 = false)
    (hLoadKeep : ∀ p ∈ loads, keepReg p.1 = false)
    (hMoveLoadRead : ∀ p ∈ moves, loadRead p.1 = false) :
    (∀ r, keepReg r = true → (fastTailEntry c moves loads).regs r = c.regs r) ∧
    (∀ r, loadRead r = true → applyMoves c.regs moves r = c.regs r) := by
  refine ⟨?_, ?_⟩
  · intro r hkr
    apply fast_tail_preserves_untouched_reg
    · intro p hp heq
      rw [heq] at hkr
      have := hMoveKeep p hp
      rw [this] at hkr
      cases hkr
    · intro p hp heq
      rw [heq] at hkr
      have := hLoadKeep p hp
      rw [this] at hkr
      cases hkr
  · intro r hlr
    apply applyMoves_preserves_disjoint
    intro p hp heq
    rw [heq] at hlr
    have := hMoveLoadRead p hp
    rw [this] at hlr
    cases hlr

/-- If a Phase 1 move list satisfies `move_written ∩ move_read = ∅` and has no
    duplicate destination, every move `(dst, src)` faithfully copies `c.regs src`
    to `dst` regardless of move ordering. -/
theorem applyMoves_copies_src_when_disjoint (rf : RegFile)
    (moves : List (Reg × Reg))
    (dst src : Reg)
    (hmem : (dst, src) ∈ moves)
    (hunique : ∀ p ∈ moves, p.1 = dst → p = (dst, src)) :
    applyMoves rf moves dst = rf src := by
  induction moves with
  | nil => cases hmem
  | cons hd tl ih =>
    rcases hd with ⟨d, s⟩
    simp only [applyMoves, writePhys]
    cases hmem with
    | head =>
      simp only [beq_self_eq_true, ↓reduceIte]
    | tail _ htl =>
      by_cases h : dst = d
      · have heq := hunique (d, s) (List.Mem.head tl) h.symm
        cases heq
        simp only [beq_self_eq_true, ↓reduceIte]
      · simp only [beq_false_of_ne h, Bool.false_eq_true, ↓reduceIte]
        exact ih htl (fun p hp hp1 => hunique p (List.Mem.tail _ hp) hp1)

/-! ## 4. Callee-Saved Pair Save/Restore Symmetry (`x19`, `x22`–`x28`) -/

/-- The 5 adjacent callee-saved save pairs emitted by `save_pairs` / `save_or_restore`
    (`one/em_frame.c:588-595`, `one/em_prologue.c:73-79`): `(19,20), (21,22), (23,24), (25,26), (27,28)`. -/
def calleePairBases : List Nat := [19, 21, 23, 25, 27]

/-- Offset below `x29` for saved pair starting at `r`, given the list of active pair bases. -/
def saveSlotIndex (active : List Nat) (r : Nat) : Option Nat :=
  let rec go (idx : Nat) : List Nat → Option Nat
    | [] => none
    | b :: bs => if b == r then some idx else go (idx + 1) bs
  go 0 active

/-- Distinct pair indices occupy disjoint 16-byte slots below `x29`. -/
theorem save_pair_slots_disjoint (idx1 idx2 : Nat) (h : idx1 ≠ idx2) :
    let off1 : Int := -16 * ((idx1 : Int) + 1)
    let off2 : Int := -16 * ((idx2 : Int) + 1)
    off1 + 16 ≤ off2 ∨ off2 + 16 ≤ off1 := by
  dsimp only
  omega

/-- Abstract callee-saved register state paired with saved memory slots keyed by register index. -/
structure CalleeState where
  regs : Nat → Nat
  slots : Nat → Nat

def savePair (st : CalleeState) (r : Nat) : CalleeState :=
  { regs := st.regs
    slots := fun k =>
      if k == r then st.regs r
      else if k == r + 1 then st.regs (r + 1)
      else st.slots k }

def restorePair (st : CalleeState) (r : Nat) : CalleeState :=
  { regs := fun k =>
      if k == r then st.slots r
      else if k == r + 1 then st.slots (r + 1)
      else st.regs k
    slots := st.slots }

/-- Saving a pair, clobbering any subset of registers, and symmetrically restoring that pair
    restores both `r` and `r + 1` to their exact entry values. -/
theorem save_restore_pair_symmetric (st : CalleeState) (r : Nat)
    (body : CalleeState → CalleeState)
    (hslots : ∀ s, (body s).slots r = s.slots r ∧ (body s).slots (r + 1) = s.slots (r + 1)) :
    let s1 := savePair st r
    let s2 := body s1
    let s3 := restorePair s2 r
    s3.regs r = st.regs r ∧ s3.regs (r + 1) = st.regs (r + 1) := by
  dsimp only
  have ⟨hs0, hs1⟩ := hslots (savePair st r)
  constructor
  · have h1 : (restorePair (body (savePair st r)) r).regs r = (body (savePair st r)).slots r := by
      simp [restorePair]
    rw [h1, hs0]
    simp [savePair]
  · have hne : (r + 1 == r) = false := by simp [beq_iff_eq]
    have h2 : (restorePair (body (savePair st r)) r).regs (r + 1) = (body (savePair st r)).slots (r + 1) := by
      simp [restorePair, hne]
    rw [h2, hs1]
    simp [savePair, hne]

/-- Counterexample: omitting a pair restore leaves a clobbered register corrupted. -/
theorem omitted_pair_restore_clobbers (vEntry vClob : Nat) (h : vClob ≠ vEntry) :
    let st : CalleeState := { regs := fun _ => vEntry, slots := fun _ => 0 }
    let s1 := savePair st 27
    let s2 : CalleeState := { s1 with regs := fun k => if k == 28 then vClob else s1.regs k }
    s2.regs 28 ≠ st.regs 28 := by
  dsimp only
  simpa [savePair] using h

/-! ## 5. 16-Byte `sp` Alignment & iOS 16 KB Page-Probe Coverage -/

/-- `sp` alignment invariant required by ARM64 hardware at memory accesses and ABI calls. -/
def SpAligned16 (sp : Int) : Prop := sp % 16 = 0

/-- Rounding `raw` frame bytes up to a multiple of 16 (`(raw + 15) & ~15`) produces a
    16-byte-aligned size that is at least `raw`. -/
def align16 (raw : Nat) : Nat := ((raw + 15) / 16) * 16

theorem align16_ge (raw : Nat) : raw ≤ align16 raw := by
  unfold align16
  omega

theorem align16_mod16 (raw : Nat) : align16 raw % 16 = 0 := by
  unfold align16
  omega

/-- Any `em_adjust_sp` step whose size is a multiple of 16 preserves `SpAligned16`. -/
theorem adjustSp_preserves_align16 (st : FrameState) (size : Nat) (allocate : Bool)
    (hsp : SpAligned16 st.sp) (hsz : size % 16 = 0) :
    SpAligned16 (adjustSp st size allocate).sp := by
  unfold SpAligned16 adjustSp at *
  cases allocate <;> simp <;> omega

/-- iOS 16 KB (`0x4000`) guard-page probe coverage: because `em_adjust_sp` probes
    every `4096` bytes (`one/em_a64.c:55-58`), no downward allocation step can ever
    skip across a `16384`-byte iOS page boundary without touching the intermediate page. -/
def iosPageBytes : Nat := 16384
def probeStrideBytes : Nat := 4096

theorem probe_stride_strictly_covers_ios_page (start endSp : Int)
    (hstep : 0 ≤ start - endSp ∧ start - endSp ≤ (probeStrideBytes : Int))
    (k : Int)
    (hcross : endSp ≤ k * (iosPageBytes : Int) ∧ k * (iosPageBytes : Int) < start) :
    (start - (k * (iosPageBytes : Int))) ≤ (probeStrideBytes : Int) := by
  unfold iosPageBytes probeStrideBytes at *
  omega

theorem ios_page_contains_four_probe_strides :
    iosPageBytes = 4 * probeStrideBytes := by
  decide

end RapidProofs.StackFrameSoundness
