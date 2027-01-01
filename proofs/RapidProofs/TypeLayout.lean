/-
  RapidProofs/TypeLayout.lean

  Formal proofs of core Swift/arm64 data layout invariants matching
  `src/codegen_abi.c` and `src/macho_emit.h`:
    1. `alignUp` divisibility, lower bound, minimality, tight upper bound, idempotence.
    2. Struct field layout fold (`cg_struct_compute_layout`): alignment, pairwise
       non-overlap, containment in `size` and `stride`, `stride` alignment.
    3. Single-payload enum extra-inhabitant (XI) tag-packing (`cg_enum_compute_layout`):
       exact encode/decode round-trip, injectivity, unused-XI disjointness, and
       tagged fallback soundness.
    4. Value-buffer inline vs out-of-line cutoff (24 bytes = 3 × 8-byte words).
-/

namespace RapidProofs.TypeLayout

/-! ## 1. Alignment (`alignUp`) -/

/-- Arithmetic alignment matching `me_align_up(x, a)` for positive alignments `a`. -/
def alignUp (x a : Nat) : Nat :=
  if a == 0 then x else ((x + a - 1) / a) * a

theorem alignUp_zero_align (x : Nat) : alignUp x 0 = x := by
  simp [alignUp]

theorem alignUp_eq_of_pos (x a : Nat) (ha : 0 < a) :
    alignUp x a = ((x + a - 1) / a) * a := by
  have hne : (a == 0) = false := by
    cases a with
    | zero => omega
    | succ n => rfl
  simp [alignUp, hne]

theorem alignUp_mod_eq_zero (x a : Nat) (ha : 0 < a) :
    alignUp x a % a = 0 := by
  rw [alignUp_eq_of_pos x a ha]
  exact Nat.mul_mod_left _ a

theorem alignUp_dvd (x a : Nat) (ha : 0 < a) :
    a ∣ alignUp x a :=
  Nat.dvd_of_mod_eq_zero (alignUp_mod_eq_zero x a ha)

theorem alignUp_ge (x a : Nat) :
    x ≤ alignUp x a := by
  cases a with
  | zero => simp [alignUp]
  | succ k =>
    have ha : 0 < k + 1 := Nat.succ_pos k
    rw [alignUp_eq_of_pos x (k + 1) ha]
    have hdiv := Nat.div_add_mod (x + (k + 1) - 1) (k + 1)
    have hmod : (x + (k + 1) - 1) % (k + 1) < k + 1 := Nat.mod_lt _ ha
    rw [Nat.mul_comm]
    omega

theorem alignUp_lt (x a : Nat) (ha : 0 < a) :
    alignUp x a < x + a := by
  rw [alignUp_eq_of_pos x a ha]
  have hdiv := Nat.div_add_mod (x + a - 1) a
  rw [Nat.mul_comm]
  omega

theorem alignUp_minimal (x y a : Nat) (ha : 0 < a) (hxy : x ≤ y) (hdvd : y % a = 0) :
    alignUp x a ≤ y := by
  rw [alignUp_eq_of_pos x a ha]
  have hy : y = (y / a) * a := by
    have h := Nat.div_add_mod y a
    rw [hdvd, Nat.add_zero] at h
    rw [Nat.mul_comm]
    exact h.symm
  have hq : (x + a - 1) / a ≤ y / a := by
    have h := Nat.div_add_mod y a
    rw [hdvd, Nat.add_zero] at h
    have hdiv_lt : (x + a - 1) / a < y / a + 1 := by
      rw [Nat.div_lt_iff_lt_mul ha]
      rw [Nat.add_mul, Nat.one_mul, Nat.mul_comm (y / a) a, h]
      omega
    omega
  rw [hy]
  exact Nat.mul_le_mul_right a hq

theorem alignUp_eq_self_of_mod_zero (x a : Nat) (ha : 0 < a) (hmod : x % a = 0) :
    alignUp x a = x := by
  apply Nat.le_antisymm
  · exact alignUp_minimal x x a ha (Nat.le_refl x) hmod
  · exact alignUp_ge x a

theorem alignUp_idempotent (x a : Nat) :
    alignUp (alignUp x a) a = alignUp x a := by
  cases a with
  | zero => simp [alignUp]
  | succ k =>
    have ha : 0 < k + 1 := Nat.succ_pos k
    exact alignUp_eq_self_of_mod_zero (alignUp x (k + 1)) (k + 1) ha
      (alignUp_mod_eq_zero x (k + 1) ha)

theorem alignUp_monotone {x y : Nat} (a : Nat) (hxy : x ≤ y) :
    alignUp x a ≤ alignUp y a := by
  cases a with
  | zero => simpa [alignUp] using hxy
  | succ k =>
    have ha : 0 < k + 1 := Nat.succ_pos k
    exact alignUp_minimal x (alignUp y (k + 1)) (k + 1) ha
      (Nat.le_trans hxy (alignUp_ge y (k + 1)))
      (alignUp_mod_eq_zero y (k + 1) ha)

/-! ## 2. Struct Field Layout Fold (`cg_struct_compute_layout`) -/

def normAlign (a : Nat) : Nat :=
  if a == 0 then 1 else a

theorem normAlign_pos (a : Nat) : 0 < normAlign a := by
  cases a with
  | zero => decide
  | succ k => simp [normAlign]

structure FieldSpec where
  size : Nat
  align : Nat
  deriving Repr, DecidableEq

structure PlacedField where
  offset : Nat
  size : Nat
  align : Nat
  deriving Repr, DecidableEq

/-- Mirrors the sequential loop in `cg_struct_compute_layout`. -/
def layoutFieldsAux (off maxAlign : Nat) : List FieldSpec → List PlacedField × Nat × Nat
  | [] => ([], off, maxAlign)
  | f :: fs =>
    let a := normAlign f.align
    let fOff := alignUp off a
    let nextOff := fOff + f.size
    let nextMax := max maxAlign a
    let (rest, totalSize, finalMax) := layoutFieldsAux nextOff nextMax fs
    ({ offset := fOff, size := f.size, align := a } :: rest, totalSize, finalMax)

structure StructLayout where
  fields : List PlacedField
  size : Nat
  align : Nat
  stride : Nat
  deriving Repr, DecidableEq

def layoutStruct (specs : List FieldSpec) : StructLayout :=
  let (fields, size, maxAlign) := layoutFieldsAux 0 1 specs
  { fields := fields, size := size, align := maxAlign, stride := alignUp size maxAlign }

theorem layoutFieldsAux_maxAlign_ge (off maxAlign : Nat) (fs : List FieldSpec) :
    maxAlign ≤ (layoutFieldsAux off maxAlign fs).2.2 := by
  induction fs generalizing off maxAlign with
  | nil => simp [layoutFieldsAux]
  | cons f fs ih =>
    simp only [layoutFieldsAux]
    exact Nat.le_trans (Nat.le_max_left _ _) (ih _ _)

theorem layoutFieldsAux_size_ge (off maxAlign : Nat) (fs : List FieldSpec) :
    off ≤ (layoutFieldsAux off maxAlign fs).2.1 := by
  induction fs generalizing off maxAlign with
  | nil => simp [layoutFieldsAux]
  | cons f fs ih =>
    simp only [layoutFieldsAux]
    have h1 : off ≤ alignUp off (normAlign f.align) := alignUp_ge off (normAlign f.align)
    have h2 : alignUp off (normAlign f.align) ≤ alignUp off (normAlign f.align) + f.size :=
      Nat.le_add_right _ _
    exact Nat.le_trans h1 (Nat.le_trans h2 (ih _ _))

theorem layoutFieldsAux_offsets_ge (off maxAlign : Nat) (fs : List FieldSpec) :
    ∀ pf ∈ (layoutFieldsAux off maxAlign fs).1, off ≤ pf.offset := by
  induction fs generalizing off maxAlign with
  | nil =>
    intro pf h
    simp [layoutFieldsAux] at h
  | cons f fs ih =>
    intro pf h
    simp only [layoutFieldsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact alignUp_ge off (normAlign f.align)
    | inr hmem =>
      have h1 : off ≤ alignUp off (normAlign f.align) + f.size :=
        Nat.le_trans (alignUp_ge off (normAlign f.align)) (Nat.le_add_right _ _)
      exact Nat.le_trans h1 (ih _ _ pf hmem)

theorem layoutFieldsAux_aligned (off maxAlign : Nat) (fs : List FieldSpec) :
    ∀ pf ∈ (layoutFieldsAux off maxAlign fs).1, 0 < pf.align ∧ pf.offset % pf.align = 0 := by
  induction fs generalizing off maxAlign with
  | nil =>
    intro pf h
    simp [layoutFieldsAux] at h
  | cons f fs ih =>
    intro pf h
    simp only [layoutFieldsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact ⟨normAlign_pos f.align, alignUp_mod_eq_zero off (normAlign f.align) (normAlign_pos f.align)⟩
    | inr hmem =>
      exact ih _ _ pf hmem

theorem layoutFieldsAux_within_size (off maxAlign : Nat) (fs : List FieldSpec) :
    ∀ pf ∈ (layoutFieldsAux off maxAlign fs).1,
      pf.offset + pf.size ≤ (layoutFieldsAux off maxAlign fs).2.1 := by
  induction fs generalizing off maxAlign with
  | nil =>
    intro pf h
    simp [layoutFieldsAux] at h
  | cons f fs ih =>
    intro pf h
    simp only [layoutFieldsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact layoutFieldsAux_size_ge _ _ fs
    | inr hmem =>
      exact ih _ _ pf hmem

theorem layoutFieldsAux_align_le_max (off maxAlign : Nat) (fs : List FieldSpec) :
    ∀ pf ∈ (layoutFieldsAux off maxAlign fs).1,
      pf.align ≤ (layoutFieldsAux off maxAlign fs).2.2 := by
  induction fs generalizing off maxAlign with
  | nil =>
    intro pf h
    simp [layoutFieldsAux] at h
  | cons f fs ih =>
    intro pf h
    simp only [layoutFieldsAux, List.mem_cons] at h
    cases h with
    | inl heq =>
      subst heq
      exact Nat.le_trans (Nat.le_max_right _ _) (layoutFieldsAux_maxAlign_ge _ _ fs)
    | inr hmem =>
      exact ih _ _ pf hmem

/-- Ordered list predicate: every earlier element ends at or before every later element starts. -/
def PairwiseNonOverlapping : List PlacedField → Prop
  | [] => True
  | pf :: rest => (∀ q ∈ rest, pf.offset + pf.size ≤ q.offset) ∧ PairwiseNonOverlapping rest

theorem layoutFieldsAux_non_overlapping (off maxAlign : Nat) (fs : List FieldSpec) :
    PairwiseNonOverlapping (layoutFieldsAux off maxAlign fs).1 := by
  induction fs generalizing off maxAlign with
  | nil => simp [layoutFieldsAux, PairwiseNonOverlapping]
  | cons f fs ih =>
    simp only [layoutFieldsAux, PairwiseNonOverlapping]
    refine ⟨?_, ih _ _⟩
    intro q hq
    exact layoutFieldsAux_offsets_ge _ _ fs q hq

theorem layoutFieldsAux_length (off maxAlign : Nat) (fs : List FieldSpec) :
    (layoutFieldsAux off maxAlign fs).1.length = fs.length := by
  induction fs generalizing off maxAlign with
  | nil => simp [layoutFieldsAux]
  | cons f fs ih =>
    simp [layoutFieldsAux, ih]

/-- Every placed field in a struct is strictly aligned to its positive alignment. -/
theorem struct_fields_aligned (specs : List FieldSpec) :
    ∀ pf ∈ (layoutStruct specs).fields, 0 < pf.align ∧ pf.offset % pf.align = 0 := by
  unfold layoutStruct
  exact layoutFieldsAux_aligned 0 1 specs

/-- Struct fields are pairwise non-overlapping in layout order. -/
theorem struct_fields_non_overlapping (specs : List FieldSpec) :
    PairwiseNonOverlapping (layoutStruct specs).fields := by
  unfold layoutStruct
  exact layoutFieldsAux_non_overlapping 0 1 specs

/-- Index-based non-overlap: for `i < j`, field `i` ends at or before field `j` starts. -/
private theorem pairwise_getElem {l : List PlacedField} (h : PairwiseNonOverlapping l)
    {i j : Nat} (hij : i < j) (hj : j < l.length) :
    (l[i]'(Nat.lt_trans hij hj)).offset + (l[i]'(Nat.lt_trans hij hj)).size ≤ (l[j]'hj).offset := by
  induction l generalizing i j with
  | nil => cases hj
  | cons hd tl ih =>
    rcases h with ⟨hhd, htl⟩
    cases i with
    | zero =>
      cases j with
      | zero => omega
      | succ j' =>
        simp only [List.getElem_cons_zero, List.getElem_cons_succ]
        apply hhd
        exact List.getElem_mem (Nat.lt_of_succ_lt_succ hj)
    | succ i' =>
      cases j with
      | zero => omega
      | succ j' =>
        simp only [List.getElem_cons_succ]
        exact ih htl (Nat.lt_of_succ_lt_succ hij) (Nat.lt_of_succ_lt_succ hj)

theorem struct_fields_indexed_non_overlapping (specs : List FieldSpec)
    {i j : Nat} (hij : i < j) (hj : j < (layoutStruct specs).fields.length) :
    let fs := (layoutStruct specs).fields
    (fs[i]'(Nat.lt_trans hij hj)).offset + (fs[i]'(Nat.lt_trans hij hj)).size ≤ (fs[j]'hj).offset :=
  pairwise_getElem (struct_fields_non_overlapping specs) hij hj

/-- Every field ends within `layout.size`. -/
theorem struct_fields_within_size (specs : List FieldSpec) :
    ∀ pf ∈ (layoutStruct specs).fields, pf.offset + pf.size ≤ (layoutStruct specs).size := by
  unfold layoutStruct
  exact layoutFieldsAux_within_size 0 1 specs

theorem struct_align_pos (specs : List FieldSpec) :
    0 < (layoutStruct specs).align := by
  unfold layoutStruct
  exact Nat.lt_of_lt_of_le (by decide : 0 < 1) (layoutFieldsAux_maxAlign_ge 0 1 specs)

theorem struct_align_ge_field_align (specs : List FieldSpec) :
    ∀ pf ∈ (layoutStruct specs).fields, pf.align ≤ (layoutStruct specs).align := by
  unfold layoutStruct
  exact layoutFieldsAux_align_le_max 0 1 specs

theorem struct_size_le_stride (specs : List FieldSpec) :
    (layoutStruct specs).size ≤ (layoutStruct specs).stride := by
  unfold layoutStruct
  exact alignUp_ge _ _

theorem struct_stride_aligned (specs : List FieldSpec) :
    (layoutStruct specs).stride % (layoutStruct specs).align = 0 := by
  unfold layoutStruct
  exact alignUp_mod_eq_zero _ _ (layoutFieldsAux_maxAlign_ge 0 1 specs |> Nat.lt_of_lt_of_le (by decide))

theorem struct_fields_within_stride (specs : List FieldSpec) :
    ∀ pf ∈ (layoutStruct specs).fields, pf.offset + pf.size ≤ (layoutStruct specs).stride := by
  intro pf hpf
  exact Nat.le_trans (struct_fields_within_size specs pf hpf) (struct_size_le_stride specs)

theorem struct_empty_layout :
    layoutStruct [] = { fields := [], size := 0, align := 1, stride := 0 } := rfl

/-! ## 3. Single-Payload Enum Extra-Inhabitant Tag-Packing (`cg_enum_compute_layout`) -/

/-- Logical value of a single-payload enum with `validCount` payload values and `numEmpty` empty cases. -/
inductive SinglePayloadEnum (validCount numEmpty : Nat) where
  | payload (v : Fin validCount)
  | empty (e : Fin numEmpty)
  deriving DecidableEq, Repr

/-- Extra-inhabitant encoding when `numEmpty ≤ xiCount` (0 extra tag bytes).
    Valid payload bit patterns occupy `0 .. validCount - 1`;
    extra inhabitants occupy `validCount .. validCount + xiCount - 1`. -/
def encodeXI {validCount xiCount numEmpty : Nat}
    (hle : numEmpty ≤ xiCount) :
    SinglePayloadEnum validCount numEmpty → Fin (validCount + xiCount)
  | .payload v => ⟨v.val, Nat.lt_of_lt_of_le v.isLt (Nat.le_add_right _ _)⟩
  | .empty e   => ⟨validCount + e.val, Nat.add_lt_add_left (Nat.lt_of_lt_of_le e.isLt hle) validCount⟩

/-- Decoder inverting `encodeXI`. Unassigned extra inhabitants map to `none`. -/
def decodeXI {validCount xiCount numEmpty : Nat}
    (repr : Fin (validCount + xiCount)) :
    Option (SinglePayloadEnum validCount numEmpty) :=
  if h : repr.val < validCount then
    some (.payload ⟨repr.val, h⟩)
  else if h2 : repr.val - validCount < numEmpty then
    some (.empty ⟨repr.val - validCount, h2⟩)
  else
    none

theorem singlePayload_xi_roundtrip {validCount xiCount numEmpty : Nat}
    (hle : numEmpty ≤ xiCount) (v : SinglePayloadEnum validCount numEmpty) :
    decodeXI (encodeXI hle v) = some v := by
  cases v with
  | payload p =>
    simp [encodeXI, decodeXI, p.isLt]
  | empty e =>
    have hnot : ¬ (validCount + e.val < validCount) := by omega
    have hsub : validCount + e.val - validCount = e.val := by omega
    simp only [encodeXI, decodeXI, hnot, ↓reduceDIte, hsub, e.isLt]

theorem singlePayload_xi_injective {validCount xiCount numEmpty : Nat}
    (hle : numEmpty ≤ xiCount) {a b : SinglePayloadEnum validCount numEmpty}
    (h : encodeXI hle a = encodeXI hle b) : a = b := by
  have hdec := congrArg (@decodeXI validCount xiCount numEmpty) h
  rw [singlePayload_xi_roundtrip hle a, singlePayload_xi_roundtrip hle b] at hdec
  exact Option.some.inj hdec

theorem singlePayload_xi_unused_none {validCount xiCount numEmpty : Nat}
    (repr : Fin (validCount + xiCount))
    (hunused : validCount + numEmpty ≤ repr.val) :
    (decodeXI (numEmpty := numEmpty) repr) = none := by
  have h1 : ¬ (repr.val < validCount) := by omega
  have h2 : ¬ (repr.val - validCount < numEmpty) := by omega
  simp [decodeXI, h1, h2]

/-- Concrete check matching `CG_TY_BOOL`: 2 valid values (`false`, `true`), 254 extra inhabitants = 256 byte values. -/
theorem bool_xi_total_space : 2 + 254 = 256 := rfl

theorem bool_optional_xi_roundtrip (v : SinglePayloadEnum 2 1) :
    decodeXI (encodeXI (by decide : 1 ≤ 254) v) = some v :=
  singlePayload_xi_roundtrip (by decide) v

/-- Remaining extra inhabitants for `Bool?` is exactly `254 - 1 = 253` unused slots. -/
theorem bool_optional_remaining_xi_none (repr : Fin (2 + 254)) (h : 3 ≤ repr.val) :
    decodeXI (numEmpty := 1) repr = none :=
  singlePayload_xi_unused_none repr h

/-- Tagged fallback when `numEmpty > xiCount`: payload gets tag `0`, empty cases get tags `1 .. numEmpty`. -/
structure TaggedRepr (validCount numEmpty : Nat) where
  tag : Fin (1 + numEmpty)
  payloadSlot : Fin validCount
  deriving DecidableEq, Repr

def encodeTagged {validCount numEmpty : Nat} (fallback : Fin validCount) :
    SinglePayloadEnum validCount numEmpty → TaggedRepr validCount numEmpty
  | .payload v => { tag := ⟨0, by omega⟩, payloadSlot := v }
  | .empty e   => { tag := ⟨e.val + 1, by omega⟩, payloadSlot := fallback }

def decodeTagged {validCount numEmpty : Nat}
    (r : TaggedRepr validCount numEmpty) :
    Option (SinglePayloadEnum validCount numEmpty) :=
  if r.tag.val == 0 then
    some (.payload r.payloadSlot)
  else if h : r.tag.val - 1 < numEmpty then
    some (.empty ⟨r.tag.val - 1, h⟩)
  else
    none

theorem singlePayload_tagged_roundtrip {validCount numEmpty : Nat}
    (fallback : Fin validCount) (v : SinglePayloadEnum validCount numEmpty) :
    decodeTagged (encodeTagged fallback v) = some v := by
  cases v with
  | payload p =>
    simp [encodeTagged, decodeTagged]
  | empty e =>
    have hne : (e.val + 1 == 0) = false := by
      simp [BEq.beq]
    have hsub : e.val + 1 - 1 = e.val := by omega
    simp only [encodeTagged, decodeTagged, hne, Bool.false_eq_true, ↓reduceIte, hsub, e.isLt, ↓reduceDIte]

theorem singlePayload_tagged_injective {validCount numEmpty : Nat}
    (fallback : Fin validCount) {a b : SinglePayloadEnum validCount numEmpty}
    (h : encodeTagged fallback a = encodeTagged fallback b) : a = b := by
  have hdec := congrArg (@decodeTagged validCount numEmpty) h
  rw [singlePayload_tagged_roundtrip fallback a, singlePayload_tagged_roundtrip fallback b] at hdec
  exact Option.some.inj hdec

/-! ## 4. Value-Buffer Inline vs Out-of-Line Cutoff (24 bytes = 3 words) -/

def wordBytes : Nat := 8
def valueBufferWords : Nat := 3
def valueBufferBytes : Nat := valueBufferWords * wordBytes

theorem valueBufferBytes_eq_24 : valueBufferBytes = 24 := rfl

def isInline (size : Nat) : Bool :=
  decide (size ≤ valueBufferBytes)

inductive BufferStorage where
  | inline (payloadSize : Nat)
  | outOfLine (ptrSize : Nat)
  deriving Repr, DecidableEq

def classifyStorage (size : Nat) : BufferStorage :=
  if isInline size then .inline size else .outOfLine wordBytes

def bufferBytesOccupied : BufferStorage → Nat
  | .inline n => n
  | .outOfLine p => p

theorem isInline_iff_le_24 (size : Nat) : isInline size = true ↔ size ≤ 24 := by
  simp [isInline, valueBufferBytes_eq_24]

theorem inline_fits_in_buffer (size : Nat) (h : isInline size = true) :
    size ≤ valueBufferBytes := by
  rw [valueBufferBytes_eq_24]
  exact (isInline_iff_le_24 size).mp h

theorem outOfLine_exceeds_cutoff (size : Nat) (h : isInline size = false) :
    valueBufferBytes < size := by
  have hnot : ¬ (size ≤ valueBufferBytes) := by
    intro hle
    have : isInline size = true := by simp [isInline, hle]
    rw [this] at h
    cases h
  omega

theorem storage_never_overflows (size : Nat) :
    bufferBytesOccupied (classifyStorage size) ≤ valueBufferBytes := by
  unfold classifyStorage
  cases h : isInline size with
  | true =>
    simp only [↓reduceIte, bufferBytesOccupied]
    exact inline_fits_in_buffer size h
  | false =>
    simp only [Bool.false_eq_true, ↓reduceIte, bufferBytesOccupied]
    decide

theorem storage_inline_exact (size : Nat) (h : size ≤ 24) :
    classifyStorage size = .inline size := by
  have hi : isInline size = true := (isInline_iff_le_24 size).mpr h
  simp [classifyStorage, hi]

theorem storage_outOfLine_exact (size : Nat) (h : 24 < size) :
    classifyStorage size = .outOfLine 8 := by
  have hi : isInline size = false := by
    simp [isInline, valueBufferBytes_eq_24]
    omega
  simp [classifyStorage, hi, wordBytes]

end RapidProofs.TypeLayout
