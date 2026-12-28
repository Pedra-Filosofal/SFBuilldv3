import Laws

namespace SFBuild

-- Executing a task may depend on a richer state than its key. Reuse is
-- justified by sufficiency and an accepted witness, never by key equality alone.
structure Rule (State Key Value : Type) where
  key : State → Key
  run : State → Value
  install : State → Value → State
  prior : Option (Key × Value)

variable {S K V : Type} [DecidableEq K]

def Sound (r : Rule S K V) : Prop :=
  Sufficient r.key r.run ∧ ∀ k v, r.prior = some (k,v) →
    ∃ s, r.key s = k ∧ r.run s = v

def incremental (s : S) (r : Rule S K V) : S :=
  match r.prior with
  | some (k,v) => r.install s (if r.key s = k then v else r.run s)
  | none => r.install s (r.run s)

def fresh (s : S) (r : Rule S K V) := r.install s (r.run s)

-- When a published value can be read back, agreement for all realizable
-- histories is also necessary. This isolates the obligation on the recipe.
theorem reuse_iff_sufficient (key : S → K) (run : S → V) (install : S → V → S)
    (read : S → V) (visible : ∀ s v, read (install s v) = v) :
    (∀ old now, incremental now (⟨key, run, install, some (key old, run old)⟩ : Rule S K V)
      = install now (run now)) ↔ Sufficient key run := by
  constructor
  · intro h old now eq
    have same := congrArg read (h old now)
    simpa [incremental, eq, visible] using same
  · intro h old now
    by_cases eq : key old = key now
    · simp [incremental, eq, h old now eq]
    · simp [incremental, Ne.symm eq]

-- A key and a product that are separately attainable may have no common
-- witness. Even the identity key is unsafe with such a record.
theorem mixed_record :
    let r : Rule Nat Nat Nat := ⟨id, id, fun _ v => v, some (1,2)⟩
    Sufficient r.key r.run ∧ ¬Sound r ∧ incremental 1 r ≠ fresh 1 r := by
  simp [Sufficient, Sound, incremental, fresh]

theorem reuse_sound (s : S) (r : Rule S K V) (h : Sound r) :
    incremental s r = fresh s r := by
  unfold incremental fresh
  cases eq : r.prior with
  | none => rfl
  | some pair =>
    obtain ⟨k,v⟩ := pair
    obtain ⟨old, key, val⟩ := h.2 k v eq
    by_cases e : r.key s = k
    · simp [e, ← val, h.1 old s (key.trans e.symm)]
    · simp [e]

-- Any finite successful schedule, including a partially demanded subgraph.
theorem incremental_eq_fresh (rs : List (Rule S K V)) (s : S)
    (h : ∀ r ∈ rs, Sound r) :
    rs.foldl incremental s = rs.foldl fresh s := by
  induction rs generalizing s with
  | nil => rfl
  | cons r rs ih =>
    simp only [List.foldl_cons]
    rw [reuse_sound s r (h r (by simp))]
    exact ih _ (fun t ht => h t (by simp [ht]))

-- Different workers can swap independent publications. Model the visible
-- products as a map, with each task owning one slot (possibly a whole group).
abbrev State := Nat → Nat
def publish (s : State) (i x : Nat) : State := fun j => if j = i then x else s j

theorem swap_independent (s : State) (i j : Nat) (a b : State → Nat) (disjoint : i ≠ j)
    (ha : ∀ x, a (publish s j x) = a s) (hb : ∀ x, b (publish s i x) = b s) :
    publish (publish s i (a s)) j (b (publish s i (a s))) =
    publish (publish s j (b s)) i (a (publish s j (b s))) := by
  rw [ha,hb]
  funext k
  simp [publish]
  grind

-- A concrete schedule for the differential runner. Slots 3 and 4 are inputs.
-- The old snapshot has both inputs and all three products equal to one.
abbrev TraceRule := Rule State (Nat × Nat) Nat
def witnessed (slot : Nat) (key : State → Nat × Nat) (eval : Nat × Nat → Nat) : TraceRule :=
  let old := key (fun _ => 1)
  ⟨key, eval ∘ key, fun s => publish s slot, some (old, eval old)⟩

theorem witnessed_sound (i : Nat) (k : State → Nat × Nat) (f : Nat × Nat → Nat) :
    Sound (witnessed i k f) := by
  refine ⟨factor k f, ?_⟩
  intro a b h
  exact ⟨fun _ => 1, (Prod.mk.inj (Option.some.inj h)).1, (Prod.mk.inj (Option.some.inj h)).2⟩

def producer (i : Nat) := witnessed i (fun s => (s (3+i),0)) (fun k => 2 - k.1%2)
def consumer := witnessed 2 (fun s => (s 0,s 1)) (fun k => if k.1 == k.2 then 1 else 2)
def schedule := [producer 0, producer 1, consumer]

theorem trace_equivalent (s : State) :
    schedule.foldl incremental s = [producer 1, producer 0, consumer].foldl fresh s := by
  rw [incremental_eq_fresh schedule s (by
    intro r hr
    simp [schedule] at hr
    rcases hr with h|h|h <;> subst r <;> apply witnessed_sound)]
  have swapped := swap_independent s 0 1 (producer 0).run (producer 1).run
    (by decide) (fun _ => rfl) (fun _ => rfl)
  exact congrArg (fun t => fresh t consumer) swapped

-- The eligibility and cause of a group can be reduced in chunks. Left ties
-- preserve the first damaged sibling, but a hard veto beats any repair.
def combine (a b : Nat) := (explain a b).1

theorem combine_assoc (a b c : Nat) : combine (combine a b) c = combine a (combine b c) := by
  simp [combine, explain, repair]
  grind

theorem combine_zero (a b : Nat) : combine a b = 0 ↔ a = 0 ∧ b = 0 := by
  simp [combine, explain]
  grind

def group (xs : List Nat) := xs.foldr combine 0

theorem group_append (xs ys : List Nat) :
    group (xs ++ ys) = combine (group xs) (group ys) := by
  induction xs with
  | nil => simp [group, combine, explain]
  | cons x xs ih =>
    change combine x (group (xs ++ ys)) = combine (combine x (group xs)) (group ys)
    rw [ih, combine_assoc]

theorem group_reusable (xs : List Nat) : group xs = 0 ↔ ∀ x ∈ xs, x = 0 := by
  induction xs with
  | nil => simp [group]
  | cons x xs ih =>
    change combine x (group xs) = 0 ↔ _
    rw [combine_zero, ih]
    simp

theorem group_repairable (xs : List Nat) :
    repair (group xs) ↔ (∀ x ∈ xs, x = 0 ∨ repair x) ∧ ∃ x ∈ xs, repair x := by
  induction xs with
  | nil => simp [group, repair]
  | cons x xs ih =>
    change repair (explain x (group xs)).1 ↔ _
    rw [group_repair, ih, group_reusable]
    simp only [List.forall_mem_cons]
    grind

-- Impact is a three-valued observable. An unresolved discovery may widen
-- the upper bound but can never erase an established dependency.
inductive Level where
  | absent | possible | definite
  deriving DecidableEq

def joinLevel : Level → Level → Level
  | .definite, _ | _, .definite => .definite
  | .possible, _ | _, .possible => .possible
  | _, _ => .absent

def level (xs : List Level) := xs.foldr joinLevel .absent

theorem impact_exact (xs : List Level) :
    level xs = .definite ↔ Level.definite ∈ xs := by
  induction xs with
  | nil => simp [level]
  | cons x xs ih =>
    change joinLevel x (level xs) = .definite ↔ _
    cases x <;> cases e : level xs <;> simp_all [joinLevel]

theorem impact_empty (xs : List Level) :
    level xs = .absent ↔ ∀ x ∈ xs, x = .absent := by
  induction xs with
  | nil => simp [level]
  | cons x xs ih =>
    change joinLevel x (level xs) = .absent ↔ _
    rw [List.forall_mem_cons, ← ih]
    cases x <;> cases level xs <;> decide

-- Translation from compile units to link inputs preserves order.
def linkInputs (units : List (Nat × Nat)) (libs : List Nat) := units.map Prod.snd ++ libs

theorem link_order (units : List (Nat × Nat)) (libs : List Nat) :
    (linkInputs units libs).take units.length = units.map Prod.snd ∧
    (linkInputs units libs).drop units.length = libs := by
  simp [linkInputs]

def validTarget (driver kind ar : Nat) (hasLib : Bool) :=
  (driver == 0 || kind != 2) && (kind != 1 || !hasLib) &&
    (ar == 0 || (driver == 0 && kind == 1))

theorem explicit_archive (driver kind ar : Nat) (lib : Bool) (nonauto : ar ≠ 0) :
    validTarget driver kind ar lib ↔ driver = 0 ∧ kind = 1 ∧ ¬lib := by
  simp [validTarget, nonauto]
  grind

-- Wire integers use four little-endian octets. The domain limit belongs
-- to the writer, while the raw reader returns all unsigned 32-bit values.
def octet (n i : Nat) := n / 256^i % 256
def unpack (a b c d : Nat) := a + 256*b + 65536*c + 16777216*d

theorem wire_roundtrip (n : Nat) (h : n < 4294967296) :
    unpack (octet n 0) (octet n 1) (octet n 2) (octet n 3) = n := by
  simp [unpack, octet]
  omega

end SFBuild
