/-
  RapidProofs/Arm64ABI.lean

  Formal proofs of arm64 / Swift ABI invariants:
    1. Register classification (`callerSaved`, `calleeSaved`, `reservedABI` = x21/x22,
       `fp`/`lr` = x29/x30, `sp` = x31) and pairwise disjointness.
    2. 16-byte stack alignment preservation across frame allocation, `stp`/`ldp`
       register-pair pushes/pops, nested calls, and exact `sp` restoration on teardown.
    3. Callee-saved register preservation through prologue save / arbitrary body /
       epilogue restore.
    4. Register-allocation non-interference soundness: distinct physical registers for
       interfering live intervals prevent simultaneous-write clobbering.
-/

import RapidProofs.TypeLayout

namespace RapidProofs.Arm64ABI

open RapidProofs.TypeLayout

/-! ## 1. Register Classification & Pairwise Disjointness -/

/-- Architectural arm64 64-bit integer register index (`0..31`, where `31` is `sp`). -/
abbrev Reg := Fin 32

def rFP : Reg := ⟨29, by decide⟩
def rLR : Reg := ⟨30, by decide⟩
def rSP : Reg := ⟨31, by decide⟩

/-- Swift arm64 `swifterror` context register (`x21`). -/
def rSwiftError : Reg := ⟨21, by decide⟩
/-- Swift arm64 async context register (`x22`). -/
def rAsyncCtx : Reg := ⟨22, by decide⟩

inductive RegClass where
  | callerSaved
  | calleeSaved
  | reservedABI
  | framePtr
  | linkReg
  | stackPtr
  deriving DecidableEq, Repr

/-- Register classification for Swift arm64 codegen. -/
def classifyReg (r : Reg) : RegClass :=
  if r.val ≤ 18 then
    .callerSaved
  else if r.val == 21 || r.val == 22 then
    .reservedABI
  else if r.val ≤ 28 then
    .calleeSaved
  else if r.val == 29 then
    .framePtr
  else if r.val == 30 then
    .linkReg
  else
    .stackPtr

def isCallerSaved (r : Reg) : Bool := classifyReg r == .callerSaved
def isCalleeSaved (r : Reg) : Bool := classifyReg r == .calleeSaved
def isReservedABI (r : Reg) : Bool := classifyReg r == .reservedABI
def isFrameOrLink (r : Reg) : Bool := classifyReg r == .framePtr || classifyReg r == .linkReg
def isStackPtr (r : Reg) : Bool := classifyReg r == .stackPtr

/-- Full architectural callee-saved range `x19..x28, x29, x30`. -/
def isArchCalleeSaved (r : Reg) : Bool :=
  (19 ≤ r.val && r.val ≤ 30)

theorem reservedABI_exact (r : Reg) :
    isReservedABI r = true ↔ r = rSwiftError ∨ r = rAsyncCtx := by
  revert r
  decide

theorem caller_callee_disjoint (r : Reg) :
    ¬ (isCallerSaved r = true ∧ isCalleeSaved r = true) := by
  unfold isCallerSaved isCalleeSaved
  cases classifyReg r <;> decide

theorem caller_reserved_disjoint (r : Reg) :
    ¬ (isCallerSaved r = true ∧ isReservedABI r = true) := by
  unfold isCallerSaved isReservedABI
  cases classifyReg r <;> decide

theorem callee_reserved_disjoint (r : Reg) :
    ¬ (isCalleeSaved r = true ∧ isReservedABI r = true) := by
  unfold isCalleeSaved isReservedABI
  cases classifyReg r <;> decide

theorem arch_callee_includes_all_saved_classes (r : Reg) :
    isCalleeSaved r = true ∨ isReservedABI r = true ∨ isFrameOrLink r = true ↔
      isArchCalleeSaved r = true := by
  revert r
  decide

theorem general_regs_partitioned (r : Reg) :
    isCallerSaved r = true ∨ isCalleeSaved r = true ∨ isReservedABI r = true ∨
      isFrameOrLink r = true ∨ isStackPtr r = true := by
  unfold isCallerSaved isCalleeSaved isReservedABI isFrameOrLink isStackPtr
  cases classifyReg r <;> decide

/-! ## 2. 16-Byte Stack Alignment Invariant -/

def stackAlign : Nat := 16

/-- Aligns a frame size request up to a 16-byte boundary. -/
def alignStackFrame (rawBytes : Nat) : Nat :=
  alignUp rawBytes stackAlign

theorem alignStackFrame_mod_16 (rawBytes : Nat) :
    alignStackFrame rawBytes % 16 = 0 :=
  alignUp_mod_eq_zero rawBytes 16 (by decide)

theorem alignStackFrame_ge (rawBytes : Nat) :
    rawBytes ≤ alignStackFrame rawBytes :=
  alignUp_ge rawBytes 16

theorem alignStackFrame_lt (rawBytes : Nat) :
    alignStackFrame rawBytes < rawBytes + 16 :=
  alignUp_lt rawBytes 16 (by decide)

/-- Abstract arm64 stack pointer state ensuring `frameBytes ≤ sp` so subtraction never underflows. -/
def allocFrame (sp rawBytes : Nat) : Nat :=
  sp - alignStackFrame rawBytes

def freeFrame (sp rawBytes : Nat) : Nat :=
  sp + alignStackFrame rawBytes

/-- Push/pop of a 64-bit register pair (`stp`/`ldp` with 16-byte stride). -/
def pushPair (sp : Nat) : Nat := sp - 16
def popPair (sp : Nat) : Nat := sp + 16

theorem allocFrame_preserves_align {sp rawBytes : Nat}
    (hsp : sp % 16 = 0) (hle : alignStackFrame rawBytes ≤ sp) :
    allocFrame sp rawBytes % 16 = 0 := by
  unfold allocFrame
  have hf : alignStackFrame rawBytes % 16 = 0 := alignStackFrame_mod_16 rawBytes
  omega

theorem freeFrame_preserves_align {sp rawBytes : Nat}
    (hsp : sp % 16 = 0) :
    freeFrame sp rawBytes % 16 = 0 := by
  unfold freeFrame
  have hf : alignStackFrame rawBytes % 16 = 0 := alignStackFrame_mod_16 rawBytes
  omega

theorem alloc_free_restores_sp {sp rawBytes : Nat}
    (hle : alignStackFrame rawBytes ≤ sp) :
    freeFrame (allocFrame sp rawBytes) rawBytes = sp := by
  unfold freeFrame allocFrame
  omega

theorem pushPair_preserves_align {sp : Nat} (hsp : sp % 16 = 0) (hle : 16 ≤ sp) :
    pushPair sp % 16 = 0 := by
  unfold pushPair
  omega

theorem popPair_preserves_align {sp : Nat} (hsp : sp % 16 = 0) :
    popPair sp % 16 = 0 := by
  unfold popPair
  omega

theorem push_pop_pair_restores_sp {sp : Nat} (hle : 16 ≤ sp) :
    popPair (pushPair sp) = sp := by
  unfold popPair pushPair
  omega

/-- Execute a sequence of nested frames (list of raw frame sizes) and tear them down in LIFO order. -/
def allocNestedFrames (sp : Nat) : List Nat → Nat
  | [] => sp
  | f :: fs => allocNestedFrames (allocFrame sp f) fs

def freeNestedFrames (sp : Nat) : List Nat → Nat
  | [] => sp
  | f :: fs => freeFrame (freeNestedFrames sp fs) f

def totalAlignedSize : List Nat → Nat
  | [] => 0
  | f :: fs => alignStackFrame f + totalAlignedSize fs

theorem totalAlignedSize_mod_16 (frames : List Nat) :
    totalAlignedSize frames % 16 = 0 := by
  induction frames with
  | nil => decide
  | cons f fs ih =>
    simp only [totalAlignedSize]
    have hf := alignStackFrame_mod_16 f
    omega

theorem nested_frames_preserve_align {sp : Nat} (frames : List Nat)
    (hsp : sp % 16 = 0) (hle : totalAlignedSize frames ≤ sp) :
    allocNestedFrames sp frames % 16 = 0 := by
  induction frames generalizing sp with
  | nil => exact hsp
  | cons f fs ih =>
    simp only [totalAlignedSize] at hle
    simp only [allocNestedFrames]
    apply ih
    · exact allocFrame_preserves_align hsp (by omega)
    · unfold allocFrame; omega

theorem nested_frames_restore_sp {sp : Nat} (frames : List Nat)
    (hle : totalAlignedSize frames ≤ sp) :
    freeNestedFrames (allocNestedFrames sp frames) frames = sp := by
  induction frames generalizing sp with
  | nil => rfl
  | cons f fs ih =>
    simp only [totalAlignedSize] at hle
    simp only [allocNestedFrames, freeNestedFrames]
    rw [ih (by unfold allocFrame; omega)]
    exact alloc_free_restores_sp (by omega)

/-! ## 3. Callee-Saved Register Preservation -/

/-- Register file mapping each architectural register to a 64-bit word value. -/
abbrev RegFile := Reg → Nat

/-- Save the values of `saved` registers from `rf` into an association snapshot. -/
def saveRegs (rf : RegFile) (saved : List Reg) : List (Reg × Nat) :=
  saved.map (fun r => (r, rf r))

/-- Restore saved register values into `rf`. -/
def restoreRegs (rf : RegFile) : List (Reg × Nat) → RegFile
  | [] => rf
  | (r, v) :: rest =>
    let rf' := restoreRegs rf rest
    fun x => if x == r then v else rf' x

theorem restoreRegs_mem_saved {rfInit rfAfter : RegFile} {saved : List Reg} {r : Reg}
    (hmem : r ∈ saved) :
    restoreRegs rfAfter (saveRegs rfInit saved) r = rfInit r := by
  induction saved with
  | nil => cases hmem
  | cons hd tl ih =>
    simp only [saveRegs, List.map_cons, restoreRegs]
    by_cases h : r = hd
    · subst h; simp
    · have hne : (r == hd) = false := beq_false_of_ne h
      simp only [hne, Bool.false_eq_true, ↓reduceIte]
      have htl : r ∈ tl := by
        cases hmem with
        | head => exact absurd rfl h
        | tail _ ht => exact ht
      exact ih htl

theorem restoreRegs_not_mem_saved {rfInit rfAfter : RegFile} {saved : List Reg} {r : Reg}
    (hnot : r ∉ saved) :
    restoreRegs rfAfter (saveRegs rfInit saved) r = rfAfter r := by
  induction saved with
  | nil => rfl
  | cons hd tl ih =>
    have hne : r ≠ hd := fun heq => hnot (heq ▸ List.Mem.head tl)
    have htl : r ∉ tl := fun hmem => hnot (List.Mem.tail hd hmem)
    simp only [saveRegs, List.map_cons, restoreRegs, beq_false_of_ne hne,
      Bool.false_eq_true, ↓reduceIte]
    exact ih htl

/-- A body transformation preserves all registers outside `clobbered`. -/
def BodyOnlyClobbers (body : RegFile → RegFile) (clobbered : List Reg) : Prop :=
  ∀ rf r, r ∉ clobbered → body rf r = rf r

/-- Full prologue-save / body / epilogue-restore execution preserves every callee-saved
    register (in fact every register outside `clobbered \ saved`). -/
theorem callee_saved_preserved
    (rfInit : RegFile)
    (saved clobbered : List Reg)
    (body : RegFile → RegFile)
    (hbody : BodyOnlyClobbers body clobbered)
    (hsub : ∀ r, isArchCalleeSaved r = true → r ∈ clobbered → r ∈ saved) :
    ∀ r, isArchCalleeSaved r = true →
      restoreRegs (body rfInit) (saveRegs rfInit saved) r = rfInit r := by
  intro r hcs
  by_cases hmem : r ∈ saved
  · exact restoreRegs_mem_saved hmem
  · rw [restoreRegs_not_mem_saved hmem]
    have hnotclob : r ∉ clobbered := fun hc => hmem (hsub r hcs hc)
    exact hbody rfInit r hnotclob

/-! ## 4. Register-Allocation Non-Interference Soundness -/

structure LiveInterval where
  vreg : Nat
  defPt : Nat
  endPt : Nat
  valid : defPt ≤ endPt
  deriving Repr, DecidableEq

/-- Two live intervals interfere iff their live ranges overlap. -/
def interferes (a b : LiveInterval) : Prop :=
  a.vreg ≠ b.vreg ∧ a.defPt ≤ b.endPt ∧ b.defPt ≤ a.endPt

/-- A coloring assigns a physical register to each virtual register. -/
abbrev RegColoring := Nat → Reg

/-- A coloring is valid w.r.t. a set of live intervals if interfering intervals receive distinct registers. -/
def ValidColoring (intervals : List LiveInterval) (color : RegColoring) : Prop :=
  ∀ a ∈ intervals, ∀ b ∈ intervals, interferes a b → color a.vreg ≠ color b.vreg

/-- Update physical register `p` with value `v`. -/
def writePhys (rf : RegFile) (p : Reg) (v : Nat) : RegFile :=
  fun r => if r == p then v else rf r

/-- Writing the definition of interval `writer` cannot clobber the value held by any
    interfering live interval `victim` under a valid coloring. -/
theorem regalloc_write_preserves_interfering
    (intervals : List LiveInterval)
    (color : RegColoring)
    (hvalid : ValidColoring intervals color)
    (writer victim : LiveInterval)
    (hw : writer ∈ intervals)
    (hv : victim ∈ intervals)
    (hint : interferes writer victim)
    (rf : RegFile)
    (newVal : Nat) :
    writePhys rf (color writer.vreg) newVal (color victim.vreg) = rf (color victim.vreg) := by
  have hneq : color victim.vreg ≠ color writer.vreg :=
    Ne.symm (hvalid writer hw victim hv hint)
  simp [writePhys, beq_false_of_ne hneq]

/-- Simultaneously writing any list of interfering writers preserves `victim`'s register value. -/
def writeMany (rf : RegFile) (color : RegColoring) : List (LiveInterval × Nat) → RegFile
  | [] => rf
  | (w, v) :: rest => writePhys (writeMany rf color rest) (color w.vreg) v

theorem regalloc_simultaneous_writes_preserve_live
    (intervals : List LiveInterval)
    (color : RegColoring)
    (hvalid : ValidColoring intervals color)
    (victim : LiveInterval)
    (hv : victim ∈ intervals)
    (writes : List (LiveInterval × Nat))
    (hw : ∀ p ∈ writes, p.1 ∈ intervals ∧ interferes p.1 victim)
    (rf : RegFile) :
    writeMany rf color writes (color victim.vreg) = rf (color victim.vreg) := by
  induction writes with
  | nil => rfl
  | cons hd tl ih =>
    rcases hd with ⟨w, val⟩
    simp only [writeMany]
    have hhd := hw (w, val) (List.Mem.head tl)
    rw [regalloc_write_preserves_interfering intervals color hvalid w victim hhd.1 hv hhd.2]
    apply ih
    intro p hp
    exact hw p (List.Mem.tail _ hp)

end RapidProofs.Arm64ABI
