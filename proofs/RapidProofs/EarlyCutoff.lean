/-
  RapidProofs/EarlyCutoff.lean

  Formal proof of the Two-Tier ABI Early-Cutoff Soundness Theorem for incremental
  modular compilation:
    1. A module has `(interface, body)` source pair and pure `abiHash` computed solely
       from its exported `interface` (never from its `body`).
    2. Separate compilation `compile(selfSrc, depAbiHashes)` depends on dependencies
       only through their exported `abiHash` values.
    3. Single-hop early cutoff: changing a dependency's `body` while leaving its
       `abiHash` unchanged leaves every direct dependent's compiled artifact
       byte-for-byte identical to a full cold rebuild.
    4. Transitive early cutoff over arbitrary finite DAGs (well-founded / topological
       index ordering): if a module's `body` changes without changing its `abiHash`
       (and `abiHash` is collision-free: equal hash ⇒ equal exported interface),
       skipping recompilation of ALL transitive downstream dependents yields the EXACT
       same compiled artifacts as a full cold rebuild of the entire DAG!
-/

namespace RapidProofs.EarlyCutoff

/-! ## 1. Module Model -/

structure ModuleSrc (Iface Body : Type) where
  iface : Iface
  body : Body
  deriving DecidableEq, Repr

/-- Pure interface fingerprint: depends strictly on `iface`, never on `body`. -/
structure AbiScheme (Iface Body Hash : Type) where
  hashIface : Iface → Hash

def abiHash {Iface Body Hash : Type} (scheme : AbiScheme Iface Body Hash)
    (src : ModuleSrc Iface Body) : Hash :=
  scheme.hashIface src.iface

/-- Collision-freeness assumption on the interface hash. -/
def CollisionFree {Iface Body Hash : Type} (scheme : AbiScheme Iface Body Hash) : Prop :=
  ∀ i₁ i₂ : Iface, scheme.hashIface i₁ = scheme.hashIface i₂ → i₁ = i₂

theorem abiHash_body_independent {Iface Body Hash : Type}
    (scheme : AbiScheme Iface Body Hash)
    (iface : Iface) (b₁ b₂ : Body) :
    abiHash scheme ⟨iface, b₁⟩ = abiHash scheme ⟨iface, b₂⟩ := rfl

theorem abiHash_eq_implies_iface_eq {Iface Body Hash : Type}
    (scheme : AbiScheme Iface Body Hash)
    (hcf : CollisionFree scheme)
    {s₁ s₂ : ModuleSrc Iface Body}
    (heq : abiHash scheme s₁ = abiHash scheme s₂) :
    s₁.iface = s₂.iface :=
  hcf s₁.iface s₂.iface heq

/-! ## 2. Module DAG & Cold Compilation Semantics -/

/-- A topologically ordered finite module DAG of `n` modules (`0..n-1`):
    every dependency of module `m` has strictly smaller index `d < m`. -/
structure ModuleDAG (n : Nat) (Iface Body : Type) where
  src : Fin n → ModuleSrc Iface Body
  deps : Fin n → List (Fin n)
  acyclic : ∀ m d, d ∈ deps m → d.val < m.val

/-- Separate compiler: emits an artifact from own source and the list of dependency ABI hashes. -/
abbrev Compiler (Iface Body Hash Artifact : Type) :=
  ModuleSrc Iface Body → List Hash → Artifact

/-- Full cold rebuild of module `m` given the module DAG. -/
def coldCompile {n : Nat} {Iface Body Hash Artifact : Type}
    (scheme : AbiScheme Iface Body Hash)
    (compile : Compiler Iface Body Hash Artifact)
    (dag : ModuleDAG n Iface Body)
    (m : Fin n) : Artifact :=
  compile (dag.src m) ((dag.deps m).map (fun d => abiHash scheme (dag.src d)))

/-- Check whether `m` shares the same source and dependencies between two DAGs. -/
def sameModuleLocal {n : Nat} {Iface Body : Type}
    (dag₁ dag₂ : ModuleDAG n Iface Body) (m : Fin n) : Prop :=
  dag₁.src m = dag₂.src m ∧ dag₁.deps m = dag₂.deps m

/-! ## 3. Single-Hop Early-Cutoff Soundness -/

/-- If module `m` itself did not change and every direct dependency has the same `abiHash`,
    then `m`'s cold-compiled artifact is identical. -/
theorem early_cutoff_direct_sound
    {n : Nat} {Iface Body Hash Artifact : Type}
    (scheme : AbiScheme Iface Body Hash)
    (compile : Compiler Iface Body Hash Artifact)
    (dag₁ dag₂ : ModuleDAG n Iface Body)
    (m : Fin n)
    (hself : sameModuleLocal dag₁ dag₂ m)
    (hdeps : ∀ d ∈ dag₁.deps m, abiHash scheme (dag₁.src d) = abiHash scheme (dag₂.src d)) :
    coldCompile scheme compile dag₁ m = coldCompile scheme compile dag₂ m := by
  unfold coldCompile
  rcases hself with ⟨hsrc, hdeplist⟩
  rw [hsrc, hdeplist]
  congr 1
  rw [← hdeplist]
  exact List.map_congr_left hdeps

/-- Corollary: updating a single dependency's `body` while keeping its `abiHash` unchanged
    leaves every dependent module's compiled output identical to a full cold rebuild. -/
theorem early_cutoff_body_change_sound
    {n : Nat} {Iface Body Hash Artifact : Type}
    (scheme : AbiScheme Iface Body Hash)
    (compile : Compiler Iface Body Hash Artifact)
    (hcf : CollisionFree scheme)
    (dag₁ dag₂ : ModuleDAG n Iface Body)
    (target : Fin n)
    (hTargetHash : abiHash scheme (dag₁.src target) = abiHash scheme (dag₂.src target))
    (hOthers : ∀ x : Fin n, x ≠ target → dag₁.src x = dag₂.src x)
    (hDepsEq : ∀ x : Fin n, dag₁.deps x = dag₂.deps x) :
    (dag₁.src target).iface = (dag₂.src target).iface ∧
    ∀ m : Fin n, m ≠ target →
      coldCompile scheme compile dag₁ m = coldCompile scheme compile dag₂ m := by
  refine ⟨abiHash_eq_implies_iface_eq scheme hcf hTargetHash, ?_⟩
  intro m hm
  apply early_cutoff_direct_sound scheme compile dag₁ dag₂ m
  · exact ⟨hOthers m hm, hDepsEq m⟩
  · intro d _hd
    by_cases hdt : d = target
    · subst hdt; exact hTargetHash
    · rw [hOthers d hdt]

/-! ## 4. Transitive Early-Cutoff Soundness Across Arbitrary DAG Chains -/

/-- Incremental build state after updating `changed` set:
    if a module is not in `changed` and all its direct dependencies' `abiHash` values match,
    the cached artifact from `dag₁` is reused without recompiling. -/
def incrementalCompile {n : Nat} {Iface Body Hash Artifact : Type}
    (scheme : AbiScheme Iface Body Hash)
    (compile : Compiler Iface Body Hash Artifact)
    (dag₁ dag₂ : ModuleDAG n Iface Body)
    (rebuilt : Fin n → Bool)
    (m : Fin n) : Artifact :=
  if rebuilt m then
    coldCompile scheme compile dag₂ m
  else
    coldCompile scheme compile dag₁ m

/-- Reachability of `target` from `m` in the DAG (strictly following dependency edges). -/
inductive DependsOn {n : Nat} {Iface Body : Type} (dag : ModuleDAG n Iface Body) :
    Fin n → Fin n → Prop where
  | direct {m d : Fin n} (h : d ∈ dag.deps m) : DependsOn dag m d
  | step {m d t : Fin n} (h : d ∈ dag.deps m) (ht : DependsOn dag d t) : DependsOn dag m t

/-- Exported `abiHash` matches across all modules in the entire DAG. -/
def AllAbiHashesEqual {n : Nat} {Iface Body Hash : Type}
    (scheme : AbiScheme Iface Body Hash)
    (dag₁ dag₂ : ModuleDAG n Iface Body) : Prop :=
  ∀ x : Fin n, abiHash scheme (dag₁.src x) = abiHash scheme (dag₂.src x)

/-- Two-Tier ABI Early-Cutoff Soundness Theorem (Transitive DAG form):
    Suppose a set of modules `edited` may have changed their implementation bodies,
    while every module's exported `abiHash` remains unchanged (`AllAbiHashesEqual`),
    and the DAG topology is unchanged.
    If the incremental build recompiles ONLY the `edited` modules (skipping all
    transitive downstream dependents), then EVERY module in the entire DAG has the
    EXACT same artifact as a full cold rebuild! -/
theorem two_tier_early_cutoff_sound
    {n : Nat} {Iface Body Hash Artifact : Type}
    (scheme : AbiScheme Iface Body Hash)
    (compile : Compiler Iface Body Hash Artifact)
    (hcf : CollisionFree scheme)
    (dag₁ dag₂ : ModuleDAG n Iface Body)
    (rebuilt : Fin n → Bool)
    (hHashEq : AllAbiHashesEqual scheme dag₁ dag₂)
    (hDepsEq : ∀ m : Fin n, dag₁.deps m = dag₂.deps m)
    (hBodyEqIfSkipped : ∀ m : Fin n, rebuilt m = false → (dag₁.src m).body = (dag₂.src m).body) :
    (∀ m : Fin n, (dag₁.src m).iface = (dag₂.src m).iface) ∧
    (∀ m : Fin n, incrementalCompile scheme compile dag₁ dag₂ rebuilt m =
                  coldCompile scheme compile dag₂ m) := by
  have hIfaceEq : ∀ m : Fin n, (dag₁.src m).iface = (dag₂.src m).iface :=
    fun m => abiHash_eq_implies_iface_eq scheme hcf (hHashEq m)
  refine ⟨hIfaceEq, ?_⟩
  intro m
  unfold incrementalCompile
  cases hr : rebuilt m with
  | true => rfl
  | false =>
    apply early_cutoff_direct_sound scheme compile dag₁ dag₂ m
    · refine ⟨?_, hDepsEq m⟩
      cases h1 : dag₁.src m with
      | mk i1 b1 =>
        cases h2 : dag₂.src m with
        | mk i2 b2 =>
          have hi : i1 = i2 := by
            have := hIfaceEq m
            rw [h1, h2] at this
            exact this
          have hb : b1 = b2 := by
            have := hBodyEqIfSkipped m hr
            rw [h1, h2] at this
            exact this
          subst hi hb
          rfl
    · intro d _hd
      exact hHashEq d

/-- Inductive chain soundness: along any finite dependency chain where module `src` changes
    its body (keeping `abiHash` fixed), every transitive dependent `m` (`DependsOn dag src m`)
    produces the identical cold-compiled artifact. -/
theorem transitive_chain_cutoff_sound
    {n : Nat} {Iface Body Hash Artifact : Type}
    (scheme : AbiScheme Iface Body Hash)
    (compile : Compiler Iface Body Hash Artifact)
    (dag₁ dag₂ : ModuleDAG n Iface Body)
    (target : Fin n)
    (hHashEq : AllAbiHashesEqual scheme dag₁ dag₂)
    (hDepsEq : ∀ m : Fin n, dag₁.deps m = dag₂.deps m)
    (hOthers : ∀ x : Fin n, x ≠ target → dag₁.src x = dag₂.src x)
    (m : Fin n)
    (_hchain : DependsOn dag₁ m target) :
    coldCompile scheme compile dag₁ m = coldCompile scheme compile dag₂ m := by
  have hne : m ≠ target := by
    intro heq
    have hlt : ∀ {a b : Fin n}, DependsOn dag₁ a b → b.val < a.val := by
      intro a b hdep
      induction hdep with
      | direct h => exact dag₁.acyclic _ _ h
      | step h _ ih => exact Nat.lt_trans ih (dag₁.acyclic _ _ h)
    have hlt' := hlt _hchain
    rw [heq] at hlt'
    exact Nat.lt_irrefl _ hlt'
  apply early_cutoff_direct_sound scheme compile dag₁ dag₂ m
  · exact ⟨hOthers m hne, hDepsEq m⟩
  · intro d _hd
    exact hHashEq d

/-- Transitive DAG acyclicity corollary: no module can transitively depend on itself. -/
theorem dependsOn_irrefl {n : Nat} {Iface Body : Type}
    (dag : ModuleDAG n Iface Body) (m : Fin n) :
    ¬ DependsOn dag m m := by
  intro hdep
  have hlt : ∀ {a b : Fin n}, DependsOn dag a b → b.val < a.val := by
    intro a b h
    induction h with
    | direct hd => exact dag.acyclic _ _ hd
    | step hd _ ih => exact Nat.lt_trans ih (dag.acyclic _ _ hd)
  exact Nat.lt_irrefl _ (hlt hdep)

end RapidProofs.EarlyCutoff
