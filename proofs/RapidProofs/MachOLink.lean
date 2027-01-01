/-
  RapidProofs/MachOLink.lean

  Formal proofs of `rapid-ld` linking invariants matching `scratch/rapid-ld/rapid_ld.c`:
    1. 16 KiB arm64 page-aligned segment layout (`PAGE_SZ = 0x4000`):
       `vmaddr` and `fileoff` alignment and pairwise non-overlap.
    2. Parallel worker-partition symbol-table determinism (`-j1 == -jN`),
       including the exact contiguous slice partitioning `(n * tid) / nthreads`.
    3. arm64 `BRANCH26` relocation bounds & two's-complement encode/decode round-trip
       over `[-134217728, 134217724]`.
    4. 4 KiB CodeDirectory page-coverage completeness, uniqueness, and last-page bounds.
-/

import RapidProofs.TypeLayout

namespace RapidProofs.MachOLink

open RapidProofs.TypeLayout

/-! ## 1. Page-Aligned Segment Layout (`PAGE_SZ = 16384`) -/

def pageSize : Nat := 16384
def execBaseVm : Nat := 0x100000000

theorem pageSize_pos : 0 < pageSize := by decide
theorem pageSize_eq_0x4000 : pageSize = 0x4000 := rfl

structure SegSpec where
  vmsize : Nat
  filesize : Nat
  deriving Repr, DecidableEq

structure PlacedSeg where
  vmaddr : Nat
  vmsize : Nat
  fileoff : Nat
  filesize : Nat
  deriving Repr, DecidableEq

/-- Sequentially lays out segments with 16 KiB page alignment on both `vmaddr` and `fileoff`. -/
def layoutSegmentsAux (curVm curFile : Nat) : List SegSpec → List PlacedSeg
  | [] => []
  | s :: rest =>
    let vm := alignUp curVm pageSize
    let fo := alignUp curFile pageSize
    let vs := alignUp s.vmsize pageSize
    let fs := alignUp s.filesize pageSize
    { vmaddr := vm, vmsize := vs, fileoff := fo, filesize := fs } ::
      layoutSegmentsAux (vm + vs) (fo + fs) rest

def layoutSegments (baseVm baseFile : Nat) (specs : List SegSpec) : List PlacedSeg :=
  layoutSegmentsAux baseVm baseFile specs

def SegsVmNonOverlapping : List PlacedSeg → Prop
  | [] => True
  | s :: rest => (∀ q ∈ rest, s.vmaddr + s.vmsize ≤ q.vmaddr) ∧ SegsVmNonOverlapping rest

def SegsFileNonOverlapping : List PlacedSeg → Prop
  | [] => True
  | s :: rest => (∀ q ∈ rest, s.fileoff + s.filesize ≤ q.fileoff) ∧ SegsFileNonOverlapping rest

theorem layoutSegmentsAux_vm_ge (curVm curFile : Nat) (specs : List SegSpec) :
    ∀ p ∈ layoutSegmentsAux curVm curFile specs, curVm ≤ p.vmaddr := by
  induction specs generalizing curVm curFile with
  | nil =>
    intro p h
    simp [layoutSegmentsAux] at h
  | cons s rest ih =>
    intro p h
    simp only [layoutSegmentsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact alignUp_ge curVm pageSize
    | inr hmem =>
      have h1 : curVm ≤ alignUp curVm pageSize + alignUp s.vmsize pageSize :=
        Nat.le_trans (alignUp_ge curVm pageSize) (Nat.le_add_right _ _)
      exact Nat.le_trans h1 (ih _ _ p hmem)

theorem layoutSegmentsAux_file_ge (curVm curFile : Nat) (specs : List SegSpec) :
    ∀ p ∈ layoutSegmentsAux curVm curFile specs, curFile ≤ p.fileoff := by
  induction specs generalizing curVm curFile with
  | nil =>
    intro p h
    simp [layoutSegmentsAux] at h
  | cons s rest ih =>
    intro p h
    simp only [layoutSegmentsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact alignUp_ge curFile pageSize
    | inr hmem =>
      have h1 : curFile ≤ alignUp curFile pageSize + alignUp s.filesize pageSize :=
        Nat.le_trans (alignUp_ge curFile pageSize) (Nat.le_add_right _ _)
      exact Nat.le_trans h1 (ih _ _ p hmem)

theorem segments_page_aligned (baseVm baseFile : Nat) (specs : List SegSpec) :
    ∀ p ∈ layoutSegments baseVm baseFile specs,
      p.vmaddr % pageSize = 0 ∧ p.vmsize % pageSize = 0 ∧
      p.fileoff % pageSize = 0 ∧ p.filesize % pageSize = 0 := by
  unfold layoutSegments
  induction specs generalizing baseVm baseFile with
  | nil =>
    intro p h
    simp [layoutSegmentsAux] at h
  | cons s rest ih =>
    intro p h
    simp only [layoutSegmentsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact ⟨
        alignUp_mod_eq_zero baseVm pageSize pageSize_pos,
        alignUp_mod_eq_zero s.vmsize pageSize pageSize_pos,
        alignUp_mod_eq_zero baseFile pageSize pageSize_pos,
        alignUp_mod_eq_zero s.filesize pageSize pageSize_pos
      ⟩
    | inr hmem =>
      exact ih _ _ p hmem

theorem segments_vm_non_overlapping (baseVm baseFile : Nat) (specs : List SegSpec) :
    SegsVmNonOverlapping (layoutSegments baseVm baseFile specs) := by
  unfold layoutSegments
  induction specs generalizing baseVm baseFile with
  | nil => simp [layoutSegmentsAux, SegsVmNonOverlapping]
  | cons s rest ih =>
    simp only [layoutSegmentsAux, SegsVmNonOverlapping]
    refine ⟨?_, ih _ _⟩
    intro q hq
    exact layoutSegmentsAux_vm_ge _ _ rest q hq

theorem segments_file_non_overlapping (baseVm baseFile : Nat) (specs : List SegSpec) :
    SegsFileNonOverlapping (layoutSegments baseVm baseFile specs) := by
  unfold layoutSegments
  induction specs generalizing baseVm baseFile with
  | nil => simp [layoutSegmentsAux, SegsFileNonOverlapping]
  | cons s rest ih =>
    simp only [layoutSegmentsAux, SegsFileNonOverlapping]
    refine ⟨?_, ih _ _⟩
    intro q hq
    exact layoutSegmentsAux_file_ge _ _ rest q hq

/-! ## 2. Parallel Worker-Partition Symbol-Table Determinism -/

/-- Exact contiguous slice boundary formula used by `rapid_ld.c` workers. -/
def workerLo (n nthreads tid : Nat) : Nat := (n * tid) / nthreads
def workerHi (n nthreads tid : Nat) : Nat := (n * (tid + 1)) / nthreads

theorem workerLo_zero (n nthreads : Nat) : workerLo n nthreads 0 = 0 := by
  simp [workerLo]

theorem workerHi_eq_next_workerLo (n nthreads tid : Nat) :
    workerHi n nthreads tid = workerLo n nthreads (tid + 1) := rfl

theorem workerHi_last (n nthreads : Nat) (ht : 0 < nthreads) :
    workerHi n nthreads (nthreads - 1) = n := by
  unfold workerHi
  have hsucc : nthreads - 1 + 1 = nthreads := by omega
  rw [hsucc]
  exact Nat.mul_div_cancel n ht

theorem workerLo_le_workerHi (n nthreads tid : Nat) :
    workerLo n nthreads tid ≤ workerHi n nthreads tid := by
  unfold workerLo workerHi
  cases nthreads with
  | zero => simp
  | succ k =>
    have hc : 0 < k + 1 := Nat.succ_pos k
    have hmul : n * tid ≤ n * (tid + 1) := Nat.mul_le_mul_left n (Nat.le_succ tid)
    have hlt : n * tid / (k + 1) < n * (tid + 1) / (k + 1) + 1 := by
      rw [Nat.div_lt_iff_lt_mul hc]
      have hdiv := Nat.div_add_mod (n * (tid + 1)) (k + 1)
      have hmod : (n * (tid + 1)) % (k + 1) < k + 1 := Nat.mod_lt _ hc
      rw [Nat.add_mul, Nat.one_mul, Nat.mul_comm (n * (tid + 1) / (k + 1)) (k + 1)]
      omega
    omega

/-- Slice `objs[lo..hi)`. -/
def listSlice {α : Type} (objs : List α) (lo hi : Nat) : List α :=
  (objs.drop lo).take (hi - lo)

private theorem listSlice_append {α : Type} (objs : List α) {a b c : Nat}
    (hab : a ≤ b) (hbc : b ≤ c) :
    listSlice objs a b ++ listSlice objs b c = listSlice objs a c := by
  unfold listSlice
  have h1 : (objs.drop a).drop (b - a) = objs.drop b := by
    rw [List.drop_drop]
    have : a + (b - a) = b := by omega
    rw [this]
  have h2 : c - a = (b - a) + (c - b) := by omega
  rw [h2, List.take_add, h1]

/-- Concatenate contiguous worker slices `[0, k)` for `tid ∈ [0, k)`. -/
def concatWorkerSlicesAux {α : Type} (objs : List α) (nthreads : Nat) : Nat → List (List α)
  | 0 => []
  | k + 1 =>
    concatWorkerSlicesAux objs nthreads k ++
      [listSlice objs (workerLo objs.length nthreads k) (workerHi objs.length nthreads k)]

def partitionForWorkers {α : Type} (objs : List α) (nthreads : Nat) : List (List α) :=
  concatWorkerSlicesAux objs nthreads nthreads

private theorem flatten_concatWorkerSlicesAux {α : Type} (objs : List α) (nthreads k : Nat) :
    (concatWorkerSlicesAux objs nthreads k).flatten =
      listSlice objs 0 (workerLo objs.length nthreads k) := by
  induction k with
  | zero =>
    simp [concatWorkerSlicesAux, listSlice, workerLo]
  | succ k ih =>
    simp only [concatWorkerSlicesAux, List.flatten_append, List.flatten_cons, List.flatten_nil,
      List.append_nil, ih]
    exact listSlice_append objs (Nat.zero_le _) (workerLo_le_workerHi objs.length nthreads k)

/-- Flattening the `nthreads`-worker partition reproduces `objs` in exact original order. -/
theorem partitionForWorkers_flatten {α : Type} (objs : List α) (nthreads : Nat) (ht : 0 < nthreads) :
    (partitionForWorkers objs nthreads).flatten = objs := by
  unfold partitionForWorkers
  rw [flatten_concatWorkerSlicesAux]
  have hfull : workerLo objs.length nthreads nthreads = objs.length := by
    unfold workerLo
    exact Nat.mul_div_cancel objs.length ht
  rw [hfull]
  simp [listSlice]

/-- Per-worker emission (parallel map over chunks) followed by chunk-order concatenation. -/
def emitParallel {Obj Sym : Type} (emitObj : Obj → List Sym) (nthreads : Nat) (objs : List Obj) :
    List Sym :=
  ((partitionForWorkers objs nthreads).map (fun chunk => chunk.flatMap emitObj)).flatten

/-- Single-threaded sequential emission (`-j1`). -/
def emitSequential {Obj Sym : Type} (emitObj : Obj → List Sym) (objs : List Obj) : List Sym :=
  objs.flatMap emitObj

private theorem flatMap_flatten {α β : Type} (f : α → List β) (xss : List (List α)) :
    (xss.map (fun xs => xs.flatMap f)).flatten = xss.flatten.flatMap f := by
  induction xss with
  | nil => rfl
  | cons xs rest ih =>
    simp only [List.map_cons, List.flatten_cons, List.flatMap_append, ih]

/-- Core determinism theorem: `-jN` emits the exact same symbol table as `-j1` for every `N ≥ 1`. -/
theorem parallel_symtab_deterministic {Obj Sym : Type}
    (emitObj : Obj → List Sym) (nthreads : Nat) (ht : 0 < nthreads) (objs : List Obj) :
    emitParallel emitObj nthreads objs = emitSequential emitObj objs := by
  unfold emitParallel emitSequential
  rw [flatMap_flatten, partitionForWorkers_flatten objs nthreads ht]

/-- Index-level determinism: every worker count `N₁, N₂ ≥ 1` yields identical symbol tables
    and hence identical symbol lookup indices at every position `idx`. -/
theorem parallel_symtab_invariant_across_workers {Obj Sym : Type}
    (emitObj : Obj → List Sym) (n1 n2 : Nat) (h1 : 0 < n1) (h2 : 0 < n2) (objs : List Obj) :
    emitParallel emitObj n1 objs = emitParallel emitObj n2 objs := by
  rw [parallel_symtab_deterministic emitObj n1 h1 objs,
      parallel_symtab_deterministic emitObj n2 h2 objs]

theorem parallel_sym_index_eq {Obj Sym : Type}
    (emitObj : Obj → List Sym) (nthreads : Nat) (ht : 0 < nthreads) (objs : List Obj)
    (idx : Nat) (hidx : idx < (emitSequential emitObj objs).length) :
    (emitParallel emitObj nthreads objs)[idx]'(by
      rw [parallel_symtab_deterministic emitObj nthreads ht objs]; exact hidx) =
    (emitSequential emitObj objs)[idx]'hidx := by
  simp [parallel_symtab_deterministic emitObj nthreads ht objs]

/-! ## 3. arm64 `BRANCH26` Relocation Bounds Soundness -/

def branch26Modulus : Nat := 67108864        -- 2^26
def branch26SignLimit : Nat := 33554432      -- 2^25
def branch26MinByte : Int := -134217728      -- -2^27
def branch26MaxByte : Int := 134217724       --  2^27 - 4
def branch26ExclusiveMaxByte : Int := 134217728 -- 2^27

theorem branch26_constants_exact :
    branch26Modulus = 2 ^ 26 ∧
    branch26SignLimit = 2 ^ 25 ∧
    branch26MinByte = -(2 ^ 27) ∧
    branch26MaxByte = 2 ^ 27 - 4 ∧
    branch26ExclusiveMaxByte = 2 ^ 27 := by
  decide

/-- Encode a 4-byte aligned signed byte offset as a 26-bit two's-complement word offset. -/
def encodeBranch26 (diff : Int) : Nat :=
  let w : Int := diff / 4
  ((w % (branch26Modulus : Int) + (branch26Modulus : Int)) % (branch26Modulus : Int)).toNat

/-- Decode a 26-bit two's-complement word offset back to a signed PC-relative byte offset. -/
def decodeBranch26 (imm26 : Nat) : Int :=
  let signedW : Int :=
    if imm26 < branch26SignLimit then (imm26 : Int) else (imm26 : Int) - (branch26Modulus : Int)
  signedW * 4

theorem branch26_in_range_iff (diff : Int) (halign : diff % 4 = 0) :
    (branch26MinByte ≤ diff ∧ diff < branch26ExclusiveMaxByte) ↔
      (branch26MinByte ≤ diff ∧ diff ≤ branch26MaxByte) := by
  unfold branch26MinByte branch26MaxByte branch26ExclusiveMaxByte
  omega

theorem encodeBranch26_lt_modulus (diff : Int) :
    encodeBranch26 diff < branch26Modulus := by
  unfold encodeBranch26 branch26Modulus
  dsimp only
  omega

/-- Exact encode/decode round-trip for every 4-byte aligned offset in `[-134217728, 134217724]`. -/
theorem branch26_roundtrip (diff : Int)
    (halign : diff % 4 = 0)
    (hlo : branch26MinByte ≤ diff)
    (hhi : diff ≤ branch26MaxByte) :
    decodeBranch26 (encodeBranch26 diff) = diff := by
  unfold decodeBranch26 encodeBranch26 branch26Modulus branch26SignLimit
    branch26MinByte branch26MaxByte at *
  dsimp only
  split <;> omega

/-- Bounds check matching `rapid_ld.c`: `diff < -(1LL << 27) || diff >= (1LL << 27)`. -/
theorem branch26_roundtrip_c_guard (diff : Int)
    (halign : diff % 4 = 0)
    (hlo : -(2 ^ 27 : Int) ≤ diff)
    (hhi : diff < (2 ^ 27 : Int)) :
    decodeBranch26 (encodeBranch26 diff) = diff := by
  have hbounds : branch26MinByte ≤ diff ∧ diff ≤ branch26MaxByte := by
    unfold branch26MinByte branch26MaxByte
    omega
  exact branch26_roundtrip diff halign hbounds.1 hbounds.2

/-! ## 4. 4 KiB CodeDirectory Page-Coverage Completeness -/

def cdPageSize : Nat := 4096

/-- Exact formula from `rapid_ld.c`: `n_slots = (code_limit + 4095) / 4096`. -/
def cdPageCount (codeSize : Nat) : Nat :=
  (codeSize + 4095) / cdPageSize

def cdPageStart (p : Nat) : Nat := p * cdPageSize

/-- Exact formula from `rapid_ld.c`: `(off + 4096 <= limit) ? 4096 : (limit - off)`. -/
def cdPageLen (codeSize p : Nat) : Nat :=
  if cdPageStart p + cdPageSize ≤ codeSize then cdPageSize else codeSize - cdPageStart p

theorem cd_zero_pages_iff (codeSize : Nat) :
    cdPageCount codeSize = 0 ↔ codeSize = 0 := by
  unfold cdPageCount cdPageSize
  omega

/-- Every byte `0 ≤ b < codeSize` falls inside page `p = b / 4096 < cdPageCount codeSize`. -/
theorem cd_byte_covered (codeSize b : Nat) (hb : b < codeSize) :
    let p := b / cdPageSize
    p < cdPageCount codeSize ∧
    cdPageStart p ≤ b ∧
    b < cdPageStart p + cdPageLen codeSize p := by
  simp only [cdPageCount, cdPageLen, cdPageStart, cdPageSize]
  split <;> omega

/-- Each byte belongs to at most one 4 KiB CodeDirectory page. -/
theorem cd_page_unique (b p1 p2 : Nat)
    (h1lo : cdPageStart p1 ≤ b) (h1hi : b < cdPageStart p1 + cdPageSize)
    (h2lo : cdPageStart p2 ≤ b) (h2hi : b < cdPageStart p2 + cdPageSize) :
    p1 = p2 := by
  simp only [cdPageStart, cdPageSize] at *
  omega

/-- Distinct CodeDirectory pages are strictly disjoint. -/
theorem cd_pages_disjoint (codeSize p1 p2 : Nat) (h : p1 < p2) :
    cdPageStart p1 + cdPageLen codeSize p1 ≤ cdPageStart p2 := by
  simp only [cdPageLen, cdPageStart, cdPageSize]
  split <;> omega

/-- For any non-empty image, the last CodeDirectory page has size in `[1, 4096]`. -/
theorem cd_last_page_size_bounds (codeSize : Nat) (hpos : 0 < codeSize) :
    let last := cdPageCount codeSize - 1
    1 ≤ cdPageLen codeSize last ∧ cdPageLen codeSize last ≤ cdPageSize := by
  simp only [cdPageCount, cdPageLen, cdPageStart, cdPageSize]
  split <;> omega

end RapidProofs.MachOLink
