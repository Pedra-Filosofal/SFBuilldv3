import Kernel

namespace SFBuild

-- An observable may be transported only along a sufficient view.
def Sufficient (view : α → β) (observe : α → γ) : Prop :=
  ∀ a b, view a = view b → observe a = observe b

theorem factor (view : α → β) (read : β → γ) : Sufficient view (read ∘ view) := by
  intro a b h
  exact congrArg read h

-- The first failure is observable. Acceptance of a concatenation is the
-- conjunction of all its checks, even for chunks with no products.
def violation (p : Output) : Nat :=
  if !(p.1.complete && p.2.complete && p.1.present && p.2.present) then 7
  else if p.1.action != p.2.action then 8
  else if p.1.product != p.2.product then 4 else 0

def firstFailure : List Output → Nat
  | [] => 0
  | p :: ps => if violation p == 0 then firstFailure ps else violation p

theorem failure_append (xs ys : List Output) :
    firstFailure (xs ++ ys) =
      if firstFailure xs == 0 then firstFailure ys else firstFailure xs := by
  induction xs with
  | nil => simp [firstFailure]
  | cons x xs ih => by_cases h : violation x = 0 <;> simp [firstFailure, h, ih]

theorem failure_iff (xs : List Output) :
    firstFailure xs = 0 ↔ ∀ p ∈ xs, Matches p.1 p.2 := by
  have single (p : Output) : violation p = 0 ↔ Matches p.1 p.2 := by
    simp [violation, Matches]
    grind
  induction xs with
  | nil => simp [firstFailure]
  | cons x xs ih =>
    by_cases h : violation x = 0 <;> simp [firstFailure, h, ih, ← single] <;> grind

def admission (done fenced stable : Bool) (xs : List Output) : Nat :=
  if !done || xs.isEmpty then 7 else if !fenced then 9
  else if !stable then 8 else firstFailure xs

theorem admission_iff (done fenced stable : Bool) (xs : List Output) :
    admission done fenced stable xs = 0 ↔ accept done fenced stable xs := by
  rw [accept_iff, ← failure_iff]
  cases done <;> cases fenced <;> cases stable <;> cases xs <;> simp [admission]

-- Normalize two opaque digest pairs to equality flags. The representative
-- need not be a real artifact, it is an input to the pure kernel only.
def residual (p : Output) : Output :=
  (⟨p.1.complete, p.1.present, (p.1.action != p.2.action).toNat,
                             (p.1.product != p.2.product).toNat⟩,
   ⟨p.2.complete, p.2.present, 0, 0⟩)

def reason (p : Output) : Nat :=
  if !p.1.complete then 7 else if !(p.2.complete && p.2.present) then 1
  else if p.1.action != p.2.action then 2 else if !p.1.present then 3
  else if p.1.product != p.2.product then 4 else 0

def observable (p : Output) := (decideReuse p.1 p.2, reason p, violation p)

theorem normalize (p : Output) : observable (residual p) = observable p := by
  by_cases a : p.1.action = p.2.action <;> by_cases b : p.1.product = p.2.product <;>
    simp [observable, residual, decideReuse, reason, violation, a, b]

theorem kernel_fibers : Sufficient residual observable := by
  intro a b eq
  rw [← normalize a, ← normalize b, eq]

def good : Output := (⟨true,true,0,0⟩, ⟨true,true,0,0⟩)

-- Exactly the three lookups used by the symbolic checker. Guard priority
-- is recovered from two matching outputs, then each sibling is isolated.
theorem factor_two (d f s : Bool) (a b : Output) :
    admission d f s [a,b] =
      let gate := admission d f s [good,good]
      let left := admission true true true [a,good]
      let right := admission true true true [b,good]
      if gate != 0 then gate else if left != 0 then left else right := by
  have hg : violation good = 0 := by decide
  cases d <;> cases f <;> cases s <;> simp [admission, firstFailure, hg]
  grind

-- Reachability spec independent of CSR order and Kahn's implementation.
abbrev Edge := Nat → Nat → Bool
def reach (nodes : List Nat) (edge : Edge) : Nat → Edge
  | 0 => edge
  | k+1 => fun a b => edge a b || nodes.any fun v => edge a v && reach nodes edge k v b

inductive Walk (vs : List Nat) (e : Edge) : Nat → Nat → Nat → Prop where
  | direct {k i j} : e i j → Walk vs e k i j
  | step {k i j m} : m ∈ vs → e i m → Walk vs e k m j → Walk vs e (k+1) i j

theorem reach_exact (vs : List Nat) (e : Edge) (k i j : Nat) :
    reach vs e k i j ↔ Walk vs e k i j := by
  constructor
  · induction k generalizing i with
    | zero => exact Walk.direct
    | succ k ih =>
      rw [reach, Bool.or_eq_true, List.any_eq_true]
      rintro (h | ⟨m, hm, pair⟩)
      · exact Walk.direct h
      · have ⟨a,b⟩ := Bool.and_eq_true_iff.mp pair
        exact Walk.step hm a (ih m b)
  · intro h
    induction h with
    | direct h => rename_i k _ _; cases k <;> simp [reach,h]
    | step hm edge _ ih =>
      rw [reach, Bool.or_eq_true, List.any_eq_true]
      exact Or.inr ⟨_, hm, Bool.and_eq_true_iff.mpr ⟨edge,ih⟩⟩

theorem reach_mono (vs : List Nat) (e : Edge) (k a b : Nat) :
    reach vs e k a b → reach vs e (k+1) a b := by
  induction k generalizing a with
  | zero => simp [reach]; grind
  | succ k ih =>
    simp only [reach, Bool.or_eq_true, List.any_eq_true, Bool.and_eq_true]
    rintro (h | ⟨v, hv, av, vb⟩)
    · exact Or.inl h
    · refine Or.inr ⟨v, hv, av, ?_⟩
      simpa only [reach, Bool.or_eq_true, List.any_eq_true, Bool.and_eq_true] using ih v vb

def influenced (nodes : List Nat) (paths : Edge) (changed : Nat → Bool) (i : Nat) :=
  changed i || nodes.any (fun j => changed j && paths j i)

theorem reuse_barrier (vs : List Nat) (paths : Edge) (dirty : Nat → Bool) (i : Nat) :
    influenced vs paths dirty i = false ↔
      dirty i = false ∧ ∀ j ∈ vs, paths j i → dirty j = false := by
  simp [influenced]
  grind

-- Digest labels are opaque. Compare normalizes only generated stamps.
structure Input where
  present : Bool
  value : Nat
  content : Nat
  stamp : Nat

def project (kind : Nat) (generated compare : Bool) (v : Input) : Option Nat :=
  if !v.present && (generated || kind != 3) then none
  else if kind == 3 then some v.present.toNat
  else if kind == 1 then some v.content
  else if kind == 2 && !(generated && compare) then some v.stamp
  else some v.value

theorem stamp_normalization (v : Input) : project 2 true true v = project 0 true true v := by
  simp [project]

theorem content_fiber (gen cmp : Bool) (a b : Input) (ha : a.present) (hb : b.present) :
    project 1 gen cmp a = project 1 gen cmp b ↔ a.content = b.content := by
  simp [project, ha, hb]

theorem exists_fiber (cmp : Bool) (a b : Input) :
    project 3 false cmp a = project 3 false cmp b ↔ a.present = b.present := by
  cases ha : a.present <;> cases hb : b.present <;> simp [project, ha, hb]

-- Two workers in rotation order. Compare ratios without rounding.
def pick (a b x y : Nat) : Nat :=
  if x < a && (y ≥ b || x*b ≤ y*a) then 1 else if y < b then 2 else 0

theorem pick_sound (a b x y : Nat) :
    (pick a b x y = 0 ↔ a ≤ x ∧ b ≤ y) ∧
    (pick a b x y = 1 → x < a ∧ (y < b → x*b ≤ y*a)) ∧
    (pick a b x y = 2 → y < b ∧ (x < a → y*a < x*b)) := by
  unfold pick
  split <;> simp_all <;> grind

-- Publication outcome for a single slot, assuming successful undo I/O.
def settle (old : Option Nat) (stage : Option Nat) (accepted : Bool) : Option Nat :=
  if accepted then stage.orElse (fun _ => old) else old

theorem rollback_pair (a b x y : Option Nat) :
    (settle a x false, settle b y false) = (a,b) := rfl

theorem publish_pair (a b : Option Nat) (x y : Nat) :
    (settle a (some x) true, settle b (some y) true) = (some x, some y) := rfl

-- An unbound scope is a wildcard. Compatibility is not transitive.
def compatible (a b : Nat) : Bool := a == 0 || b == 0 || a == b
theorem bound_scope (a b : Nat) (ha : a ≠ 0) (hb : b ≠ 0) :
    compatible a b ↔ a = b := by simp [compatible, ha, hb]

theorem scope_counterexample :
    compatible 1 0 ∧ compatible 0 2 ∧ ¬compatible 1 2 := by decide

def portable (forced pinned hashed stamp : Bool) := !forced && !pinned && hashed && !stamp
def receipt (hit executed ro eligible key probe : Bool) : Bool × Bool :=
  ( !hit || (eligible && key && probe), !hit && executed && !ro && eligible )

theorem imported_requires_both (e ro ok k p : Bool) :
    receipt true e ro ok k p = (true, false) ↔ ok ∧ k ∧ p := by
  simp [receipt, and_assoc]

theorem no_export (hit run ro f h bytes stamp key probe : Bool)
    (blocked : ro ∨ f ∨ h ∨ ¬bytes ∨ stamp) :
    (receipt hit run ro (portable f h bytes stamp) key probe).2 = false := by
  simp [receipt, portable]
  grind

-- Partial history is a right-biased map, independent of dictionary IDs.
def merge (old delta : Nat → Option Nat) (i : Nat) :=
  (delta i).orElse fun _ => old i

theorem merge_assoc (a b c : Nat → Option Nat) :
    merge (merge a b) c = merge a (merge b c) := by
  funext i
  cases h : c i <;> simp [merge, h]

theorem retained (old delta : Nat → Option Nat) (i : Nat) (h : delta i = none) :
    merge old delta i = old i := by simp [merge, h]

-- Binding and shape precede observation. Only slot zero can own discoveries.
def claims (binding count : Bool) (discovery : Bool) (slots : List (Bool × Bool)) :=
  binding && count && slots == [(true, discovery), (true, false)]

theorem claims_exact (binding count disc a b x y : Bool) :
    claims binding count disc [(a,x),(b,y)] ↔ binding ∧ count ∧ a ∧ x = disc ∧ b ∧ ¬y := by
  simp [claims, and_assoc]

-- Select a repairable discrepancy only when all siblings admit repair.
-- The first discrepancy determines both the reason and its path.
def repair (r : Nat) := r == 3 || r == 4
def explain (a b : Nat) : Nat × Nat :=
  if a == 0 || (repair a && b != 0 && !repair b) then (b,1) else (a,0)

theorem group_repair (a b : Nat) :
    repair (explain a b).1 ↔
      (a = 0 ∨ repair a) ∧ (b = 0 ∨ repair b) ∧ (repair a ∨ repair b) := by
  simp [explain, repair]
  grind

-- Clean performs one group-wide preflight. A modified member vetoes deletion.
def clean (products : List Nat) : List Nat :=
  if products.all (· ≤ 1) then products.map (fun _ => 0) else products

theorem clean_preserves (xs : List Nat) (h : ∃ x ∈ xs, x > 1) : clean xs = xs := by
  unfold clean
  split
  · simp_all
    grind
  · rfl

-- A second barrier guards the commit after E1 has accepted the artifacts.
def commit (accepted cancelled pendingTicket : Bool) :=
  accepted && !cancelled && !pendingTicket

theorem commit_sound (done fenced stable cancelled ticket : Bool) (xs : List Output) :
    commit (admission done fenced stable xs == 0) cancelled ticket ↔
      done ∧ fenced ∧ stable ∧ xs ≠ [] ∧ (∀ p ∈ xs, Matches p.1 p.2) ∧ ¬cancelled ∧ ¬ticket := by
  simp [commit, admission_iff, accept_iff, and_assoc]

-- A completed fast execution can only write provisional records. Both modes
-- still require the final cancellation and remote ticket checks.
def checkpoint (fast accepted cancelled ticket : Bool) :=
  let saved := commit (fast || accepted) cancelled ticket
  (saved, saved && fast)

theorem checkpoint_trusted (fast accepted cancelled ticket : Bool) :
    checkpoint fast accepted cancelled ticket = (true, false) ↔
      ¬fast ∧ accepted ∧ ¬cancelled ∧ ¬ticket := by
  cases fast <;> simp [checkpoint, commit, and_assoc]
  grind

-- An outstanding ticket prevents disposal even after the process exits.
def retainStage (remote ticket staged : Bool) := remote && ticket && staged

theorem retain_iff (remote ticket staged : Bool) :
    retainStage remote ticket staged ↔ remote ∧ ticket ∧ staged := by
  simp [retainStage, and_assoc]

-- A pinned execution must be admissible to the same transport as a pool member.
def validHost (s : String) :=
  !s.isEmpty && !s.startsWith "-" &&
  s.toList.all (fun c => c.isAlphanum || "._@:-".toList.contains c)

def pinned (host : String) (identity optionTool : Bool) :=
  validHost host && identity && !optionTool

theorem pinned_admissible (s : String) (ident opt : Bool) :
    pinned s ident opt → validHost s ∧ ident ∧ ¬opt := by
  simp [pinned, and_assoc]

-- In-flight ownership journal: the valid list patterns and the clean guard.
-- Path bytes, sort order and checksum are checked by the C conformance cases.
def inflightValid (pattern : Nat) : Option (List String) :=
  match pattern with
  | 1 => some ["a"]
  | 2 => some ["a", "z"]
  | 3 => some ["a", "m", "z"]
  | _ => none

def inflightCleanable (claims history : Nat) : Bool :=
  (List.range 3).all fun i => !(claims.testBit i) || history.testBit i

-- Conflict marker, existing manifest and differing contents decide the
-- disposition of a shared-cache manifest. The order matches the C enum.
inductive ManifestAction where
  | write | keep | blocked | quarantine
  deriving DecidableEq

def manifestAction (contested old same : Bool) : ManifestAction :=
  if contested then .blocked
  else if !old then .write
  else if same then .keep else .quarantine

def manifestCode : ManifestAction → Nat
  | .write => 0
  | .keep => 1
  | .blocked => 2
  | .quarantine => 3

-- Lexicographic timestamp order, compared exactly like sfz_later.
def later (a b : Int × Int) : Bool :=
  a.1 > b.1 || (a.1 == b.1 && a.2 > b.2)

theorem later_iff (a b : Int × Int) :
    later a b = true ↔ a.1 > b.1 ∨ (a.1 = b.1 ∧ a.2 > b.2) := by
  simp [later]

theorem later_irrefl (a : Int × Int) : later a a = false := by
  simp [later]

end SFBuild
